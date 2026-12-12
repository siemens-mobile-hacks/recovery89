# Recovery89

![Recovery89 main menu on a BenQ-Siemens EL71](docs/screenshots/menu.png)

Recovery89 lets you restore a BenQ-Siemens EL71, E71 or S68 from a memory card,
even when the firmware won’t start.

[Installation](#installation)

## Restore from SD card

![Restore options with All except bootcore selected](docs/screenshots/restore.png)

Restore a full backup or a single region from a `.bin` file.
Choose “All except bootcore” to keep Recovery89 installed.

## Backup to SD card

![Flash regions and their sizes in the backup menu](docs/screenshots/backup.png)

Back up the entire flash or select individual regions.
Recovery89 saves the files in `/backup/` and verifies each one.

## Apply patch (VKP)

![Applying a VKP patch from the memory card](docs/screenshots/patch.png)

Choose a `.vkp` file on the card to apply or undo a patch.
Recovery89 checks for conflicts before you confirm.

## Start V-Klay via USB

![V-Klay checking the phone’s flash over USB](docs/screenshots/vklay.png)

Use V_Klay or x65flasher to read and write the phone’s flash over USB.

## Mount Fullflash via USB

![Fullflash mounted with bootcore protection enabled](docs/screenshots/fullflash.png)

Copy `FULLFLASH.bin` to your computer or open individual regions in `BLOCKS/`.
Edits change the phone’s flash directly. The bootcore is write-protected by default.

## Mount SD & FFS via USB

![Memory card and internal storage mounted as two drives](docs/screenshots/storage.png)

Browse the memory card and the phone’s internal storage as separate drives.
Eject both before disconnecting.

## Installation

1. Copy `build/recovery.elf` to `/boot/recovery.elf` on a FAT16, FAT32 or exFAT memory card.
2. Back up the phone’s flash, then apply the bootcore patch `build/emergency_menu.vkp`. Stop if the flasher reports a conflict.
3. Insert the card. With the phone off, hold `*` and `#`, then press the red power key.

To update Recovery89, replace `/boot/recovery.elf` on the card. You only need to install the patch once.
