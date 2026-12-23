UniFi Viewer (no operating system)
==================================

Put it on a stick
1. Format a USB stick as FAT32.
2. Copy the EFI and UVIEW folders to the top of the stick.
3. In the PC's BIOS: Secure Boot off, Network Stack on, CSM off. Boot from the stick.
4. The screen shows "Ready to adopt". Adopt "UP Viewport" in UniFi Protect and give it a live view.

Settings page: http://<address on the screen>. It asks for the PIN shown on the screen.
Press I on a keyboard to show the address, PIN and log at any time.
Press Esc, then Enter, to restart the PC, for example to get back to the menu of a stick with several programs.

Install on the PC's own drive
Settings page > Install on this PC > Find drives.
- "Add next to what is there" keeps the drive's contents and puts UniFi Viewer first in the boot menu.
- "Erase and install" wipes the whole drive.
The adoption and settings go along. Take the stick out and restart.

Update
Settings page > Update > choose viewer.efi. If the new version doesn't start twice, the old one comes back.
You can also copy the EFI and UVIEW folders over the old ones.

Firmware offered by Protect
Protect sees a normal Viewport and offers its firmware. Pressing Update there is fine: nothing is installed, the viewer
only tells Protect it now runs that version. Its own version is on the screen (key I) and on the settings page.

What is kept
Adoption and settings are in UVIEW\state, which releases never contain. A second copy is in the PC's own
firmware memory, so a wiped or brand-new stick on the same PC is still the same adopted Viewport.
"Forget this Protect console" clears both.
UVIEW\state holds the device's private key and Protect token: don't share a used stick or that folder.

SCREEN STUCK AT A SMALL SIZE (such as 800x600)
  1. In the BIOS, turn CSM / Legacy boot off (boot mode: UEFI only).
  2. Still small? The viewer copies any graphics drivers it finds in the PC's
     firmware to UVIEW\found and writes what it sees to UVIEW\graphics.txt.
     Make a folder UVIEW\drivers and copy one driver (.efi) into it, with
     vbt1.bin renamed to vbt.bin if there is one. Then boot again.
  If a driver stops the PC, it restarts by itself and skips that driver.
  If the screen stays black, delete UVIEW\drivers.
  Use only drivers from this PC's own firmware or its maker.
