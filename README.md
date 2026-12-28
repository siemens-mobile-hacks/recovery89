# Recovery89

![Recovery89 main menu on a BenQ-Siemens EL71](docs/screenshots/menu.png)

Recovery89 lets you restore a BenQ-Siemens EL71, E71 or S68 from a memory card or from the phone’s own memory, even when the firmware won’t start.

[Installation](#installation)

## Memory card or phone memory

![Restore flash asking for the memory card or the phone memory](docs/screenshots/drives.png)

Restore, backup, patch and Run ELF first ask where the files are:

- “Memory card”;
- “Phone memory”, the FFS drive `0:`. Without a card Recovery89 goes there directly.

A file on the phone memory cannot change the flash that holds it.
Recovery89 refuses to restore or back up a region that overlaps the FFS when the file is on the FFS.

## Restore flash

![Restore options with All except bootcore selected](docs/screenshots/restore.png)

Restore a full backup or a single region from a `.bin` file.
Choose “All except bootcore” to keep Recovery89 installed.

### Write a file at an address

![Address of a file prefilled with the start of FIRMWARE](docs/screenshots/address.png)

Any other `.bin` file goes to an address you choose. A region file can too: press OK (“Address”).

1. Pick the target region. FIRMWARE is selected by default.
2. Edit the address. It starts at the region’s start; `A0040000` and the offset `40000` mean the same.
3. Confirm. Recovery89 warns when the file goes beyond the region or overwrites the bootcore.

Hex digits are typed as on a phone keypad:

| Key | Press repeatedly for |
|---|---|
| `2` | `2`, `A`, `B`, `C` |
| `3` | `3`, `D`, `E`, `F` |
| other digits | the digit |

The address and the size need no block alignment: the rest of each block keeps its contents.

## Backup flash

![Flash regions and their sizes in the backup menu](docs/screenshots/backup.png)

Back up the entire flash or select individual regions.
Recovery89 saves the files in `/backup/` and verifies each one.

## Apply patch (VKP)

![Applying a VKP patch from the memory card](docs/screenshots/patch.png)

Choose a `.vkp` file to apply or undo a patch.
Recovery89 checks for conflicts before you confirm.

## Run ELF

![ELF files in /boot on the memory card](docs/screenshots/elf.png)

Choose a program to start it instead of Recovery89:

- a bare-metal ARM `.elf` file;
- a `.img` image for Preloader89: a PMB8876 Siemens BSP image, loaded at the address in its header and started there. The board in the header is not checked.

| Program | SDRAM starts at |
|---|---|
| linked for `0xB0000000` | `0xB0000000` |
| any other, including a position-independent ELF | `0xA8000000` |

The program may take all of SDRAM except the last 1 MiB, which the loader uses: 7 MiB of 8 MiB, 15 MiB of 16 MiB.
Recovery89 measures the SDRAM when it starts; “Phone info” shows its size.

How the program starts:

1. Recovery89 stops the hardware it used and turns off the MMU, the caches and interrupts.
2. A loader in the internal SRAM reads the file into SDRAM, over Recovery89 itself.
3. The loader jumps to the program. If it cannot read the file, the phone restarts into the firmware.

## Boot menu (boot.ini)

![Boot menu counting down to the default item](docs/screenshots/boot-menu.png)

When a `boot.ini` exists, Recovery89 starts with a boot menu instead of the main menu.
Each section of `boot.ini` adds an item that starts a program, given by `elf` or `img`:

```ini
; comments start with ; or #
timeout = 5
default = Linux

[Linux]
elf = /boot/linux.elf
```

Keys before the first section set up the menu and the display:

| Key | Meaning | Default |
|---|---|---|
| `timeout` | Seconds before the default item starts; `0` waits for a key. Up to 3600. | `5` |
| `default` | Name of the section that is selected and started when the time runs out. | first section |
| `backlight_timeout` | Seconds without a key press before the backlight goes off; `0` keeps it on. Up to 3600. | `30` |

A `boot.ini` with only these keys and no section sets them without showing the boot menu.
With the backlight off, the first key press only turns it back on.

In the boot menu:

- any key stops the countdown;
- “Emergency Recovery” or Back opens the main menu, which lists the same items under “Reboot system now”.

Recovery89 reads both files, in this order:

| Drive | File |
|---|---|
| memory card | `/boot/boot.ini` |
| phone memory | `/System/boot/boot.ini` |

A path in `boot.ini` is relative to its own drive.
When both files set the same key, the phone memory value wins.

## Start V-Klay via USB

![V-Klay checking the phone’s flash over USB](docs/screenshots/vklay.png)

Use V_Klay or x65flasher to read and write the phone’s flash over USB.
When V_Klay quits, the phone waits for the next session; Back leaves the mode.

## Start V-Klay via serial

Use V_Klay with a serial data cable on the phone’s connector.
Set the boot speed to 115200; V_Klay may then switch to any Chaos speed up to 3250000.
When V_Klay quits, the phone waits for the next session at 115200; Back leaves the mode.

## Start V-Klay via Bluetooth

Pair the computer with the phone named “EL71 Recovery” (or the phone’s model).
The phone then asks for the PIN: press OK to use the PIN on the screen, or type the PIN the computer shows.
Then open the computer’s Bluetooth serial port for the phone in V_Klay.
The phone offers one Serial Port service and accepts its connection only once the link is encrypted.
The pairing lasts until the mode is left; the next start shows a new PIN.
When V_Klay quits, the phone waits for the next session; Back leaves the mode and turns Bluetooth off.

## Share files via Bluetooth

Browse, copy and delete files on the memory card and in the phone memory from a computer over Bluetooth.
Pair the computer with the phone named on the screen; the PIN works as in [V-Klay via Bluetooth](#start-v-klay-via-bluetooth).
The top folder lists `SD` and `FFS`; `FFS` is the phone memory that the other modes use.
Back closes the connection and turns Bluetooth off.

| Service | RFCOMM channel | Clients |
|---|---|---|
| OBEX File Transfer | 2 | Dolphin's Bluetooth view, `kioclient ls obexftp://<address>/`, `obexctl` |
| Serial Port | 1 | tools for Siemens phones, such as `@sie-js/serial`: AT commands, then OBEX after `AT^SQWE=3` and back to AT after `+++` |

## Mount Fullflash via USB

![Fullflash mounted with bootcore protection enabled](docs/screenshots/fullflash.png)

Copy `FULLFLASH.bin` to your computer or open individual regions in `BLOCKS/`.
Edits change the phone’s flash directly. The bootcore is write-protected by default.

## Mount SD & FFS via USB

![Memory card and internal storage mounted as two drives](docs/screenshots/storage.png)

Browse the memory card and the phone’s internal storage as separate drives.
Eject both before disconnecting.

## Installation

1. Download `recovery.elf` and the bootcore patch for your phone from the [latest release](https://github.com/siemens-mobile-hacks/recovery89/releases/latest).
2. Copy `recovery.elf` to `/boot/recovery.elf` on a FAT16, FAT32 or exFAT memory card, or to `0:\System\boot\recovery.elf` in the phone memory. The S68 has no card slot and needs the phone memory.
3. Back up the phone’s flash, then apply the bootcore patch. Stop if the flasher reports a conflict.
4. With the phone off, hold `*`, then press the red power key.

Recovery89 starts from the memory card when the card has it, otherwise from the phone memory.
To update Recovery89, replace `recovery.elf`. You only need to install the patch once.

| Bootcore | Phones | Patch |
|---|---|---|
| x85bc | EL71, E71, S68, C81, M81, M72, CL61 | `emergency_menu_x85bc.vkp` |
| x75bc | S75, SL75 | `emergency_menu_x75bc.vkp` |

Each patch carries the bootcore's original code as old data: a flasher refuses the patch on another bootcore and can undo it.

## Releases

1. Raise `VERSION` in `project()` in `CMakeLists.txt` and push it to `master`.
2. The [Release](.github/workflows/release.yml) workflow builds the project and publishes `recovery.elf`, `emergency_menu_x85bc.vkp` and `emergency_menu_x75bc.vkp` as release `vX.Y.Z`.

The workflow does nothing when the release of that version exists.
