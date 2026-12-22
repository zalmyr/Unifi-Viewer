UNIFI VIEWER (small Linux)

ALREADY RUNNING UNIFI VIEWER?
  Open its settings page (the address is on the screen), go to Update, choose viewer.efi. No need to touch the stick.
  Its network address changes the first time, because the Linux version uses its Ubiquiti-style MAC on the network too.
  The new address is on the screen.

NEW STICK
  1. Format a USB stick as FAT32.
  2. Copy the EFI and UVIEW folders onto it.
  3. In the PC's BIOS turn Secure Boot off, and start from the stick (the entry that begins with UEFI:).
  The CSM and Network Stack settings don't matter.

INTERNAL DRIVE
  Settings page, Install on this PC. After that the stick can come out.

IF SOMETHING IS WRONG
  A new version that doesn't start is replaced by the one before it, after a few restarts.
  Settings page, Update, "Go back to the version before" does the same by hand.
  Video looks wrong: settings page, Picture, Video decoding, CPU only.
  Screen stays black: the settings page still works. UVIEW\log.txt and UVIEW\kernel.txt on the stick say what happened.
  UVIEW\linux-options.txt (one line, optional) is added to the Linux start-up options, for example: nomodeset

WHAT'S INSIDE
  Linux and drivers are Alpine Linux packages; versions.txt lists them. Sources: https://pkgs.alpinelinux.org and
  https://gitlab.alpinelinux.org/alpine/aports. Licences of the other parts are in licenses.
