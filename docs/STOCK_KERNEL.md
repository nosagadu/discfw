# The stock kernel: interfaces, quirks, blobs

discfw runs on the Linux 4.4.94 kernel of FiiO firmware V2.57 (`xImage`, SHA-256 `1a9484ef…0ed2`, in `mtd1`). This page gives the kernel interfaces that discfw uses, the kernel bugs that discfw works around, and the FiiO files that discfw must have. For the hardware, refer to [HARDWARE.md](HARDWARE.md). For the reasons why the user space uses uClibc-ng, 32-bit `time_t` and NaN2008, refer to [DEVELOPMENT.md](DEVELOPMENT.md#design).

## Kernel facts

- The kernel is `4.4.94 SMP PREEMPT`, HZ = 100, built with the Ingenic toolchain (gcc 7.2). Module vermagic: `4.4.94 SMP preempt mod_unload MIPS32_R2 32BIT`. The modules have no module versions.
- The kernel has no swap, no kexec, no initrd, no IPv6, no cpufreq and no cpuidle. Because there is no swap, zram is not possible.
- Built-in drivers: squashfs (LZO), UBIFS, FiiO's exFAT driver, vfat, configfs USB gadget (ACM, mass storage, UAC2), USB host with hubs, HID, `usb-storage` and `snd-usb-audio` ([USB host](#usb-host)), ext4, XFS, NTFS, FUSE, Bluetooth (`btbcm`, `hci_uart`), `cfg80211`.
- CPU clock: user space can change the CPCCR divider through `/dev/mem`. The kernel time uses the separate 24 MHz OST, so the change does not affect it. But a lower clock does not decrease the battery current.
  - We measured on battery, with Wi-Fi on and the screen off. The current was the same at all clocks from 200 to 1200 MHz, idle and during playback.
  - discfw keeps the CPU at 1.2 GHz.
- RTC (32.768 kHz crystal): it counts while the player is off. It holds Unix time in UTC.
  - FiiO's driver initializes the RTC at the first open of `/dev/rtc0`. If the marker (`HSPR` = `RTCV`) or the divider is not set, the driver resets the RTC to 2020-03-01.
  - Like the stock firmware, discfw reads the RTC at boot (`hwclock -s`). It writes the RTC after an NTP sync and at shutdown.
- Kernel messages go to UART3 (`ttyS3`, 115200 baud). 10 seconds after a panic, the kernel restarts the player.

## FiiO files discfw uses

The image does not contain these files.

- `S11modules` mounts the root file system of FiiO's recovery system (`mtd4`, `/dev/mtdblock_bbt_ro4`, squashfs) read-only at `/fiio`. It stays mounted until shutdown.
- The installers write discfw only to a player with FiiO's recovery system recovery 18. V2.57 and V2.73 contain the same recovery 18. Thus all players have these exact files.
- `/usr/libexec/discfw/fiio-insmod NAME` checks a module against `/etc/fiio/sha256`. Then it loads the module with the parameters in `/etc/fiio/modules`. These parameters are the same as in FiiO's V2.57 `.sh` scripts. The `soc_msc.sh` of the recovery system is different (`msc1_cd_method=cd-internal`).
- `S35radio` checks the radio firmware against `/etc/fiio/sha256` before it loads `bcmdhd`. `/lib/firmware/wifi_bcm/` and `bt_bcm/` contain symlinks into `/fiio`. These are the paths that are built into `bcmdhd` and `S35radio`.
- If a file is not there or its hash is incorrect, discfw writes a log message (`logread | grep fiio`). Then it continues without that part. Without `soc_msc`, there is no microSD card, no Wi-Fi and no Bluetooth.

| File in `/fiio` | License | Use in discfw | Loaded by |
|---|---|---|---|
| `module_driver/utils.ko` | GPL | Helper library for the other modules: GPIO names, pin functions. It also registers `/dev/log_manager`, which no program opens. | `S11modules` |
| `module_driver/soc_utils.ko` | GPL | The 32.768 kHz sleep clock of the radio on PE23. `bcmdhd` turns it on and off. You cannot unload this module. | `S11modules` |
| `module_driver/soc_msc.ko` | GPL v2 | The microSD card and SDIO (Wi-Fi) host. Refer to [SD card and SDIO](#sd-card-and-sdio). | `S11modules` |
| `module_driver/bcmdhd.ko` | GPL and additional rights | Wi-Fi, and the power line of the Bluetooth half. The recovery build (Aug 29) has the same version as the V2.57 build (101.10.591.91.40). | `S35radio` |
| `lib/firmware/wifi_bcm/fw_bcm43438a1.bin` | Broadcom, proprietary | Wi-Fi firmware | `bcmdhd` |
| `lib/firmware/wifi_bcm/nvram_ap6212a.txt` | proprietary | board calibration for the radio | `bcmdhd` |
| `lib/firmware/bt_bcm/BCM4343A1_001.002.009.1026.1055.hcd` | Broadcom, proprietary | Bluetooth patch | `brcm_patchram_plus` |

- discfw does not load `soc_watchdog.ko`, `soc_gpio.ko`, `soc_efuse.ko` and the other modules of the recovery system. The V2.57 `soc_adc.ko` is not in the recovery system.
- discd reads the ADC itself ([ADC](#adc-jack-and-usb-detection)). `discreset` controls the watchdog itself ([Reboot](#reboot-watchdog-reset)). No program uses `/dev/gpio` or the eFuse.
- `bcmdhd` imports functions from each of the 3 modules that discfw loads.
- discfw does not use the other radio files in the recovery system. These are the factory-test Wi-Fi firmware, `BCM43438_A1.cal`, and 6 Bluetooth patches for other chips and revisions.
- discfw has its own `wifi_bcm/config.txt` with `PM=2` and `mpc=1` (refer to [Other workarounds](#other-workarounds)). The `config.txt` of the recovery system has `PM=0`.
- `bcmdhd` reads `config.txt` from the directory of its nvram path, `/lib/firmware/wifi_bcm/`, not from `/fiio`.
- Settings → About shows a list of these parts (`usr/share/discfw/blobs.tsv`).
- For the stock restore, the flasher app builds the stock root file system again from FiiO's official V2.57 update file: `https://fiio-firmware.fiio.net/DISC/SNOWSKY_DISC_update_20260909_v257.zip` (SHA-256 `2bfad000609440bcbf492468e9e5f8f3d5e0bade797323431a15b5755688bfcf`).

The kernel and the modules are GPL, but their source is not available from FiiO at this time. The open-source page of FiiO is `https://fiio.com/opensourcelicenses`. It has a written offer (`support@fiio.net`). The post-build check makes the build fail if the image contains a `.ko` file, or a firmware file other than `config.txt`.

## DAC: CS43131 driver

This is FiiO's own driver, not an ALSA driver. It has 2 nodes:

- `/dev/cs43131`: chip A, I2C 0x30. This node also mutes and powers the 2 chips.
- `/dev/cs43131c`: chip C, 0x32.

The ioctl type is `'M'`, with a 1-byte payload. Header: [`src/discd/cs43131_ioctl.h`](../src/discd/cs43131_ioctl.h).

| ioctl | Node | Function |
|---|---|---|
| `_IO(0x2d)`, `_IO(0x2e)` | A | `0x2d` mutes the 2 chips, `0x2e` unmutes them. Each sleeps 12 ms. |
| `_IOW(0x2d)`, `_IOW(0x42)` | A | volume of chip A, outputs A and B |
| `_IOW(0x2f)`, `_IOW(0x44)` | C | volume of chip C, outputs A and B |
| `_IOW(0x34)` | A | sample rate code (`SP_SRATE`) of chip A |
| `_IOW(0x36)` | C | Sample rate code of chip C. Then it sleeps 150 ms and powers up the 2 chips. |
| `_IO(0x2f)` | A | low power: mute, power down, amplifiers off |
| `_IO(0x30)` | A | power down |
| `_IOW(0x3e)`, `_IOW(0x40)` | A, C | digital filter. The byte goes directly to `PCM_FILT_OPT` (0x090000): 0x00 fast low-latency, 0x80 slow low-latency, 0xC0 slow phase-compensated, 0x40 fast phase-compensated, 0x20 NOS, 0x02 wideband. FiiO's wideband is the fast low-latency filter with the high-pass filter. It does not set the wideband bit of the chip (0x04). |
| `_IOW(0x46)` | A | DRE on or off, but it has no effect on DRE: it writes `0x0C0010` instead of `0x0C0001`. DRE is on after a chip reset. discd does not use this ioctl. It writes `0x0C0001` to the 2 chips through `/dev/i2c-3` after each open. |
| `_IO(0x28)`, `_IO(0x2b)` | A, C | Health check. If the chip is not healthy, it resets the chip. On A, it sleeps 500 ms. |
| `_IOW(0x38)`, `_IOW(0x3c)` | A, C | mode: 0 PCM, 1 DoP, 3 force a full re-init |

Sample rate codes (`SP_SRATE`, the same on the 2 chips):

| Rate (Hz) | 32000 | 44100 | 48000 | 88200 | 96000 | 176400 | 192000 | 352800 | 384000 |
|---|---|---|---|---|---|---|---|---|---|
| Code | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |

Rules (`discd` obeys them):

- When a program opens a node, the driver does a full chip init (approximately 0.5 s of sleeps). It sets the filter of the 2 chips to 2.
- When a program closes `/dev/cs43131`, the driver does the deepest power-down. It mutes and powers down the 2 chips, sets RST and PWR_EN low, then turns off the amplifiers (≈ 0.29 s). `_IO(0x30)` does the same, but keeps RST and PWR_EN high. A close of `/dev/cs43131c` has no effect.
- discd keeps the 2 nodes open while it uses the DAC. To power down the DAC, discd closes them. A cold start (open, filter, rate) takes ≈ 1.2 s. `_IO(0x30)`, then a close and a new open, takes 1.5 s.
- Rate change: chip A first, then chip C. Only `SP_SRATE` changes. The clock setup is the same for the 44.1 kHz and 48 kHz families.
- Do not set the same rate again. The rate ioctl of chip C always sleeps 150 ms.
- Volume is attenuation in 0.5 dB steps: `0x00` = 0 dB, `0xFF` = the most quiet.
- Measured: mute or unmute ≈ 50 ms, chip C rate change ≈ 160 ms.

## Audio: PCM and routing

- Play to `hw:0,3` (AS-DMA channel 3 → I2S3), `S32_LE`, 2 channels, at the sample rate of the track. `S95audio` sets the route: `amixer -c 0 cset name=LO3_MUX LI11`.
- **Stale DMA pointer** (`sound/soc/ingenic/as-v2/as-dma.c`):
  - `.pointer` returns a position that only the period interrupt updates. Only `open()` resets it, because there is no `.prepare`.
  - After stop → prepare → start on the same open PCM, the first position that the driver gives is the old position.
  - If this position is equal to the start threshold, the stream underruns 60 µs after each start and does not recover. If not, the first ~0.5 s of audio plays at the incorrect position.
  - **Rule: do not start a stopped PCM again on the same handle. Close it and open it again** (≈ 1.5 ms).
  - MPD patch `0002-alsa-reopen-instead-of-prepare-after-stop` does this after a skip or a seek, and in underrun recovery. shairport-sync patch `0001` does this after a flush or an underrun.
- **Buffer size steps:** the driver accepts only some buffer sizes. Thus `snd_pcm_hw_params_set_buffer_time_near()` fails at 44.1 kHz if it runs before the period is set. MPD patch `0001` sets the period first, as `aplay` does.
- The ALSA mixer shows only the internal codec of the SoC and the routes. The only DAC controls are the ioctls above.
- **S/PDIF output:** `hw:0,4` (AS-DMA channel 4) with `LO2_MUX` = `LI12`. The signal goes out on PC14 through the 3.5 mm jack.
  - The transmitter accepts only 16-bit to 24-bit samples. `S32_LE` fails with `EINVAL`. An ALSA `plug` selects S32 if its slave format is not set.
  - The transmitter also accepts 352.8 and 384 kHz, but receivers do not support these rates. The stock firmware plays 44.1–192 kHz.
  - The stock firmware changes no GPIO for S/PDIF. It only powers down the CS43131 (amplifiers off) and plays to the other PCM.

## USB gadget: UAC2

- FiiO's `configfs_composite_bind` removes all other functions from a configuration that has `uac2`. Thus the gadget for USB DAC mode is only `uac2`, with no serial port.
- If you remove `uac2` from such a configuration, the configuration is empty. A new bind then fails ("needs at least one function").
- `c_srate` takes 1 value. The rates that the PC sees are fixed in the kernel: 32, 44.1, 48, 88.2, 96, 176.4, 192, 352.8 and 384 kHz. You can write the attributes only before you link the function into a configuration.
- Capture only (PC → player): an isochronous adaptive endpoint without feedback. There is no feature unit, so the PC has no volume control. Sound card `FIIO_UAC2_Gadget`, `S32_LE`, 2 channels. The capture PCM accepts only the current `c_srate`.
- The kernel ignores the sample-rate request of the PC. It guesses the rate from the size of the first packet. Thus it can report a 44.1 kHz stream as 48 kHz.
- The kernel writes this value to `c_srate` and sends a uevent on the misc device `usb_dac` (`UAC_STATE=START`, `UAC_SRATE`, `UAC_FORMAT=PCM|DSD`).
- When the PC stops a stream (alt setting 0), the kernel sends nothing. Thus `discuac` measures the rate from the data.
- An unbind during a stream queues work in memory that `rmdir` frees. Thus discfw never removes the gadget. To leave USB DAC mode, the player must restart.

## Charger: SGM41513

The FiiO driver has these ioctls on `/dev/sgm41513` (type `'I'`):

| ioctl | Function |
|---|---|
| `_IO('I',0x28)` | charge off: `REG00=0x37`, `REG01=0x06` |
| `_IO('I',0x29)` | full charge profile: `REG00..07 = 37 16 AD FA 78 8F E6 4C`, PB27 = 0 |
| `_IO('I',0x2a)` | `REG02=0x21` (600 mA) |
| `_IO('I',0x2c)` | USB host power (OTG boost), PB27 = 1 |

`0x28` and `0x29` both write `REG00=0x37`: a 2.4 A input limit on all power sources. Thus discd does not use them for charge control. discd uses `0x29` only to turn off the boost after you disconnect a USB device. At that time, no source is connected, and the next connection sets the limit again (`REG00=0x24` on a PC port).

For charge control, discd reads and writes the registers directly through `/dev/i2c-2` (address 0x1a, `I2C_SLAVE_FORCE`). The FiiO driver stays bound. Datasheet: [SGM41513 (SG Micro)](https://www.sg-micro.com/rect/assets/58a4fe4d-da1d-49a3-b312-5664211d9016/SGM41513_SGM41513A_SGM41513D.pdf).

| Register | Content |
|---|---|
| `REG00` | Input current limit, 100 mA + 100 mA × n. The charger sets it when a power source is connected (`0x24` = 500 mA on a PC port). |
| `REG01` | Bit 5 `OTG_CONFIG`: 1 = 5 V boost (USB host power). Bit 4 `CHG_CONFIG`: 1 = charge. `0x16` = on, `0x06` = off. |
| `REG02` | Charge current, from a table: `0x2D` = 1320 mA (stock), `0x21` = 600 mA. |
| `REG04` | Charge end voltage. `0x78` = special code for 4.350 V (stock). Other values: 3.856 V + 32 mV × n in bits 7:3. |
| `REG05` | `0x8F`: I2C watchdog off, so the written bits stay. Termination on, safety timer 16 h. |
| `REG07` | Bit 5 `BATFET_DIS` = ship mode (not used). |
| `REG08` | Status, read-only. Bits 7:5: power source (000 none, 001 USB port, 010 adapter, 111 OTG). Bits 4:3: charge stage (00 no charge, 01 pre-charge, 10 fast, 11 done). Bit 2: power good. |
| `REG09`, `REG0E` | A read clears them. Do not poll them. |

discd does the charge control every 5 s (`src/discd/power.c`):

- It reads the gauge and `REG08`. It changes only `REG01` bit 4 and the current bits of `REG02`.
- The charge stops at `battery.limit` %. While the player stays connected, the charge starts again when the battery level decreases by `battery.resume_drop` %. When you connect a power source, the charge starts if the battery is below the limit.
- `battery.current` selects 1.3 A or 0.6 A. Above the `battery.temp_max` battery temperature, discd stops the charge (3 °C hysteresis).
- On battery power, discd always turns the charge on again. Thus a discd crash never blocks the charge. When the player is off, the settings of the stock driver apply.
- At each boot, the probe of the charger driver resets the charger and turns the charge on. This occurs approximately 2 s after the kernel starts.
- discd takes control 4.3 s after the kernel starts. inittab starts discd after `rcS` (approximately 1.3 s of scripts).
- Thus, at each boot on USB power, the battery charges for approximately 2 s above the limit. This is approximately 0.4 mAh at 600 mA.
- While the boost is on (`REG01` bit 5), discd changes nothing. It reports the battery as not powered.

## Fuel gauge: CW2217

`/sys/class/power_supply/cw221X-bat/` contains `capacity` (%), `voltage_now` (µV), `current_now` (always 0, also on battery), `temp` (0.1 °C), `cycle_count` and `health`. There is no `status` file, no `online` file and no charger power supply. Thus discd reads the charge state from `REG08` of the charger.

The driver polls the gauge each second (`cw_bat_work`, 100 jiffies): voltage, capacity, temperature, current, cycle count and register 0xA6. Each poll is a burst of approximately 22 I2C-2 interrupts that takes approximately 0.1 s. No setting changes the interval. The FiiO charger driver has no periodic work.

The battery current is in register 0x0E: signed 16-bit, big-endian, negative during discharge. discd reads it over I2C (`ma`). From a shell: `i2ctransfer -f -y 2 w1@0x64 0x0e r2`.

1 count = 0.783 mA. This agrees with a 2 mΩ sense resistor. We calibrated it against the regulated charge current of the charger:

- 600 mA gave 765 counts, and 1320 mA gave 1687 counts.
- The input limit was raised, so that it did not limit the charge. REG0A showed no DPM.
- With the charge held on USB power, the register gives 2 counts.
- A value of 10 mΩ (0.16 mA per count) gives values that are 4.9× too low.

## USB-C: AW35615

The kernel has a full Type-C and PD stack, with sysfs files in `/sys/bus/i2c/devices/2-0022/control/`. It is safe to read `typec_state` (`4 AttachedSink` on a PC port). **Trap:** a *read* of `control/reinitialize` initializes the chip again. Do not read all files in that directory (for example with `grep -r`).

## USB host

- Role: `/sys/class/usb_role/13500000.otg_new-role-switch/role` (`none`, `host`, `device`). The ACM gadget can stay bound. A device enumerates approximately 0.1 s after you write `host`.
- The AW35615 is dual-role with Try.SNK (`port_type drp`, `sink_pref 1`). A USB-C sink goes `2 Unattached` → `9 TrySink` → `6 AttachedSource` in approximately 0.5 s.
  - Then the kernel itself turns on the boost of the charger (`REG00=0x0B`, `REG01=0x26`, `REG08` power source 111, PB27 = 1).
  - The role stays `device`.
- **Bug:** the kernel never turns off the boost. After you disconnect the device (`2 Unattached`), 5 V stays on the port. `_IO('I',0x29)` turns it off (`REG01=0x16`, PB27 = 0). After that, the kernel detects a PC as usual.
- `snd-usb-audio` is built in (UAC1 and UAC2).
- You can change the id of the sound card: `printf DiscUSB > /sys/class/sound/cardN/id`. Write no newline. `/proc/asound/DiscUSB` then also changes.
- If you disconnect the external USB DAC during playback, the stream ends with `ENODEV`. The kernel removes the sound card and its index when the last client closes it.
- We measured with a FiiO KA5 (2972:0055; UAC2 asynchronous, 44.1–768 kHz, S16_LE, S24_3LE, S32_LE; mixer `PCM` −63.5–0 dB with a switch).
  - All rates play correctly.
  - At 768 kHz: approximately 3 % CPU and 8,000 `otg` interrupts per second.
  - Battery current: approximately 250 mA idle with the external USB DAC powered, 340 mA during playback, 100 mA after the boost goes off.
- The kernel also has the drivers for USB hubs, keyboards, mice and USB storage. discd keeps the host role for these devices. discui reads keyboards and mice (`/dev/input`, found by their keys and axes), discsys reads media keys. discfw does not use a disk at this time.

| Devices | Built-in drivers |
|---|---|
| Hubs | `hub`. The DWC2 driver has transaction translator support. Thus low-speed and full-speed devices operate behind a high-speed hub. |
| Keyboards, mice | `usbhid`, `hid-generic`, `hiddev`, `hidraw`, `evdev`. There are no vendor HID drivers, no `mousedev`, no `joydev` and no `uinput`. |
| Storage | `usb-storage` (Bulk-Only, CB, UFI) and SCSI disk. There is no UAS. Thus a UAS device uses Bulk-Only. |
| File systems | ext4, XFS, vfat, exFAT (FiiO's driver), NTFS, FUSE |
| Audio | `snd-usb-audio`, USB MIDI |

- The kernel has no driver for these devices:
  - USB serial adapters (FTDI, CP210x, CH341, PL2303) and CDC ACM devices.
  - USB network adapters (`usbnet`, RNDIS, CDC Ethernet).
  - Bluetooth adapters (`btusb`), UVC cameras, USB Wi-Fi adapters and printers.
- We did a test with a bus-powered GenesysLogic hub (05e3:0610, 4 ports). We connected 3 devices to the hub:
  - Low-speed keyboard (1a2c:0b2a): the key events arrived on `/dev/input/event*`. The Caps Lock LED operated. Thus the kernel can also send reports to the keyboard.
  - Full-speed mouse (30fa:1140): the movement, the wheel and 5 buttons arrived.
  - 8 TB SATA SSD in an ASMedia enclosure (174c:55aa): `sda`. Its ext4 partition mounted read-only. A sequential read gave approximately 35 MB/s.
  - The devices enumerated 1–1.5 s after the role change. The disk was ready after approximately 3 s.
  - Battery current with the 3 devices and the screen on: approximately 264 mA.
- discd keeps the host role while a device on the port has a kernel driver: a hub, a keyboard, a mouse, a disk or a USB DAC.
  - discd refuses a device that has no driver after 2 s. It also refuses the port if no device is on it for 10 s.
  - When discd refuses a device, it sets the role `device`. If the player supplies the port, discd also turns off the 5 V output. discd does not change them again until you disconnect the device.
  - The devices behind a hub enumerate 0.3–1 s after the hub.
- A USB-C hub with Power Delivery and a charger can charge the player and operate as a hub at the same time. We did a test with a keyboard on such a hub:
  - The charger of the hub supplies the player: `4 AttachedSink`, `pwr_role` `Sink`, `data_role` `DFP`, `pe_state` `36 peSinkReady`, PD revision 3.0. The `sink_current` value is 3.0 A.
  - The kernel does not set the role `host` for `AttachedSink`. discd sets it when `data_role` is `DFP`. discd does not change the 5 V output for this connection.
  - The keyboard enumerates in approximately 1 s. The key events arrive, and the battery charges at the same time (`REG08=0x34`, approximately 450 mA, input limit 500 mA).
  - When you disconnect the hub, discd sets the role `device` again.
- **Trap:** a USB keyboard also connects to the VT keyboard handler and to the SysRq handler. The kernel sets `kernel.sysrq` to 1.
  - Alt+SysRq+B starts the restart path of the kernel immediately. This path leaves the player dark ([Reboot](#reboot-watchdog-reset)). Thus discfw sets `kernel.sysrq` to 0 at boot.
  - Ctrl+Alt+Del sends SIGINT to init. discfw has no `ctrlaltdel` action in `inittab`, thus nothing occurs.
  - We did not do a test of these 2 key combinations.

## SD card and SDIO

- `soc_msc` operates 2 controllers: `mmc1` is the microSD slot (MSC2), and `mmc0` is the SDIO link to the Wi-Fi chip (MSC1). MSC0 is off.
- The FiiO parameters set `broken-cd` for the microSD slot and give no card-detect pin. Thus the MMC core checks the slot each second: 1 `mmc1` interrupt per second when idle. Hot-plug of the microSD card is possible because of these checks.
- `bcmdhd` supplies power to the radio and turns on its 32.768 kHz clock (`soc_utils`). Then it starts the SDIO card scan itself (`jzmmc_manual_detect`). When Wi-Fi is off, its threads (`dhd_dpc_sdio`, `dhd_rxf_sdio`, `dhd_watchdog_th`, `ext_eventd`) stay asleep.

## Screen, touch, backlight

| Interface | Function |
|---|---|
| `/dev/lcd_st77916` `_IO(0xEF,1)`, `_IO(0xEF,2)` | panel sleep in, sleep out |
| `/dev/cst816t` `_IO(0xEF,3)`, `_IO(0xEF,4)` | touch deep sleep, wake (reset pulse) |
| `/sys/class/backlight/backlight/brightness` | 0–40 |
| `/sys/class/backlight/backlight/bl_power` | backlight power |

**Trap:** `FBIOBLANK` with `FB_BLANK_POWERDOWN` turns off the panel power, and unblank does not turn it on again. The screen stays dark until the player restarts. Thus discsys turns off the screen with the sleep ioctls and the backlight.

## Buttons

`x2000_key` on `/dev/input/event0`. The kernel itself sorts the pushes into types. Short pushes and double pushes arrive after the gesture ends, as a press event immediately followed by a release event.

A hold arrives in real time. The kernel sends a press event when it detects the hold, then a repeat event approximately each 40 ms. It sends a release event at the real release.

Codes:

| Button | Push | Push 2 times | Hold |
|---|---|---|---|
| Play | 250 | 269 | 268 |
| Volume + | 251 | 266 | 263 |
| Volume − | 252 | 267 | 262 |
| Power | 265 (screen on), 259 (screen off) | None | 264 |

## ADC: jack and USB detection

The ADC of the SoC (SADC, 6 channels, 10 bit, 1.8 V reference) is at `0x10070000`, IRQ 19. FiiO's `soc_adc.ko` makes it available as `/dev/jz_adc_aux_0..5`, but discfw does not load this module. discd controls the registers itself through `/dev/mem`.

| Offset | Use |
|---|---|
| `0x00` | Bit 15: power off. The bit reads back when done. Bit *n*: start a conversion on channel *n*. The hardware clears it when done. |
| `0x04` | bit 0: out of reset (1 after boot) |
| `0x08` | interrupt mask, bits 0–5 (1 = masked) |
| `0x0c` | Done flags, bits 0–5. The hardware sets them also when masked. Write 1 to clear a flag. |
| `0x10`, `0x14`, `0x18` | Data: channels 0, 2 and 4 in bits 0–9; channels 1, 3 and 5 in bits 16–25. mV = raw × 1800 ÷ 1024. |
| `0x20` | clock dividers: FiiO writes `0x00630177` (reset value `0x00041000`) |
| `0x24` | bits 0–15: settle time: FiiO writes 1 (reset value 0) |

- Clock gate: CPM `CLKGR0` (`0x10000020`) bit 13, 1 = stopped. Without `soc_adc`, the kernel stops this clock at boot. Thus discd clears the bit 1 time, when it starts. This read-modify-write has no lock against the clock code of the kernel.
- At start, discd does these steps: power off, mask all interrupts, clear the flags, write FiiO's clock and settle values, power on. Then it waits for bit 15 to clear, and 2 ms more.
- Each poll: clear flag 2, set start bit 2, wait for flag 2 (up to 5 ms), read channel 2.
- **4.4 mm plug = channel 2.** Approximately 1242 mV with no plug, approximately 1655–1662 mV with a plug in the jack.
  - The bands of the stock firmware: ≥ 1501 or 801–949 = a plug, 1151–1349 = no plug. Other values keep the last state. A slow insertion went through 1037 mV.
  - The stock firmware accepts a change after 4 polls of 330 ms. If you remove the plug during playback, it pauses.
  - discd polls each 250 ms and accepts a change after 2 polls. `discctl status` shows `jack44mv`.
- The stock firmware reads channel 1 (thresholds 501 and 100) only while the USB-C controller (`/dev/aw35615`) reports a sink role.
- Idle values of channels 0–5: 0, 1620, 1242, 567, 444, 550. A 4.4 mm plug changes only channel 2.
- **The 3.5 mm plug is GPIO PB20.** It is high while a plug is in the jack. A 3.5 mm plug changes no ADC channel. discd reads PB20 from the GPIO registers through `/dev/mem`. The headphone detection of the CS43131 is off in PCM mode (`HP_DETECT=0x04`).

## Reboot: watchdog reset

The restart path of the kernel (`reboot(2)`) leaves the player dark and stopped. Thus `/sbin/reboot` is a wrapper. Init does the normal shutdown, then `/usr/sbin/discreset` resets the player with the watchdog. The player is on USB again after approximately 7 s. Power-off operates correctly without a workaround.

`discreset` writes the registers through `/dev/mem`, in the same sequence as FiiO's `soc_watchdog.ko` (`_IO('W',0x10)` on `/dev/jz_watchdog`):

1. CPM `CLKGR0` (`0x10000020`): clear bit 18 (`gate_tcu`). The kernel leaves the clock of the timer unit stopped.
2. TCU `TSCR` (`0x1000203C`) = `0x10000`: start the clock of the watchdog.
3. Watchdog registers, in this sequence:
   - `TCER` (`0x10002004`) = 0.
   - `TCSR` (`0x1000200C`) = 2: RTC clock input, no prescaler.
   - `TDR` (`0x10002000`) = 0.
   - `TCNT` (`0x10002008`) = 0.
   - `TCER` = 1. A compare value of 0 resets the player immediately.

## Other workarounds

- **Wi-Fi and Bluetooth share 1 radio.** With Wi-Fi power save off (stock `PM=0`), Bluetooth audio stopped for approximately 1 s each 4 s. discfw sets `PM=2` in `config.txt`. It runs `iw dev wlan0 set power_save on` after link-up and after each DHCP lease.
- **Wi-Fi without a link kept its radio on.** The stock `config.txt` sets `wl_preinit=mpc=0`. If Wi-Fi was on but had no link, for example with no saved network in range, it drew 104 mA idle, not 66 mA. discfw sets `mpc=1`, so the chip turns off the radio between scans. The current is then approximately 2 mA above Wi-Fi off. This has no effect on a connected link.
- **`bcmdhd` must have a 1 MB physically contiguous buffer** when it loads.
  - After hours of uptime, this can fail (`-ENOMEM`). A failed load leaks a platform device.
  - Thus `S35radio` loads `bcmdhd` at boot and never unloads it. The chip stays off until you turn on Wi-Fi or Bluetooth.
  - Fallback: drop caches, compact memory, try again.
- **BlueZ and dual-mode Bluetooth headphones:** the default mixed scan found only the LE side and paired over LE, without A2DP. Thus, to pair, discfw scans `bredr` only and turns `pairable on` first. If `pairable` is off, BlueZ does not keep the pairing.
- **Rare NAND read error:** at the first cold boot after a write, the kernel read a page of the root file system incorrectly 1 time. 16 bytes had an offset of 1 byte.
  - Squashfs has no data checksums. The bad page stayed in the page cache, and a program crashed at each start. The data in the NAND was correct.
  - `guard` (init starts it) drops the page cache after 3 crashes, service restarts or squashfs errors in 10 s. When `guard` starts, it also drops the page cache 1 time if such events occurred since boot.
  - `scripts/disc-verify` reads `mtd2` back over USB and compares each block with the image.
- **No IPv6:** no program answers AAAA queries for the name of the player. A patch makes `mdnsd` answer with an NSEC record (RFC 6762 §6.1). macOS, iOS and Windows obey this record. Avahi on Linux still waits 5 s for AAAA. Use `ssh -4` or `AddressFamily inet`.
- **Reverse DNS:** many routers never answer PTR queries for private addresses. Thus the reverse lookup of dropbear took approximately 45 s for each login. The build of dropbear uses `BR2_PACKAGE_DROPBEAR_DISABLE_REVERSEDNS`.
- **exFAT `stat` is slow on a cold cache:** approximately 35 ms for each entry on a 1 TB microSD card. A folder with 784 entries took 27 s, but `readdir` alone took 4 ms.
  - **Rule: list folders with `readdir` and `d_type`. Do not `stat` each entry.**
  - `readdir` lists some entries (`*.BMK`, names cut to 20 characters), but their lookup fails with `ENOENT`. Skip these entries.
