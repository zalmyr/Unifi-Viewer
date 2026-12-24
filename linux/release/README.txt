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

WHICH COMPUTERS
  Any 64-bit PC with UEFI: Intel or AMD, network by cable, 2 GB of memory or more. One viewer.efi for all of them.
  Intel graphics from about 2013 on decode the video themselves; AMD and other graphics leave it to the processor.
  With AMD or Nvidia the screen keeps the size the PC started with.
  Not covered: Wi-Fi, ARM boards such as the Raspberry Pi, and PCs with only an old-style BIOS.

HYPER-V (unifi-viewer.vhdx)
  1. Copy unifi-viewer.vhdx to a folder outside the git checkout: the VM writes to it.
  2. Create a VM: Generation 2, 2048 MB of memory without Dynamic Memory, 2 or more processors, "Use an existing virtual hard disk".
  3. Network: an External switch, on the same network as the Protect console. "Default Switch" is hidden behind the PC, so Protect can't find the viewer there.
  4. Settings, Security: turn Secure Boot off.
  5. Start it. The screen shows its address and PIN. Adopt it in Protect; it is a separate Viewport from the one on the mini PC.

  The same steps in PowerShell as administrator, after changing the path and the switch name:

  New-VM -Name "UniFi Viewer" -Generation 2 -MemoryStartupBytes 2GB -VHDPath C:\VMs\unifi-viewer.vhdx -SwitchName "External"
  Set-VMFirmware "UniFi Viewer" -EnableSecureBoot Off
  Set-VMMemory "UniFi Viewer" -DynamicMemoryEnabled $false
  Set-VMProcessor "UniFi Viewer" -Count 4
  Start-VM "UniFi Viewer"

  If it says "UniFi Viewer could not start", the rest of that line says which step failed and why.

  Updates go through the settings page there too, with the same viewer.efi.

FIRMWARE OFFERED BY PROTECT
  Protect sees a normal Viewport and offers its firmware. Pressing Update there is fine: nothing is installed, the viewer
  only tells Protect it now runs that version. Its own version is on the screen (key I) and on the settings page.

INTERNAL DRIVE
  Settings page, Install on this PC. After that the stick can come out.
  Next to Windows it needs 70 MB free on the drive's boot partition, often more than there is: Windows usually makes it only 100 MB.
  Erase and install removes Windows and everything else on that drive. It asks for a code that is shown on the PC's screen.

SETTINGS PAGE
  https:// and the address on the screen. The browser warns once that it doesn't know the certificate; go ahead.
  The first time, choose a password with the PIN shown on the screen. After that the PIN is gone and only the password works.
  Forgot it? On the PC's keyboard press I, then R, then Enter, and choose a new one.
  It signs out half an hour after the last thing you did, and answers only the local network.

KEYBOARD (not needed)
  I shows the address and log. Esc, then Enter, restarts the PC, for example to get back to the menu of a stick
  with several programs. Without Enter the question goes away after 15 seconds.

IF SOMETHING IS WRONG
  A new version that doesn't start is replaced by the one before it, after a few restarts.
  Settings page, Update, "Go back to the version before" does the same by hand.
  Video looks wrong: settings page, Picture, Video decoding, CPU only.
  Screen stays black: the settings page still works. UVIEW\log.txt and UVIEW\kernel.txt on the stick say what happened.
  A graphics driver that fails is left out from the next start on (UVIEW\basic-video.txt). Choosing Automatic decoding again tries it once more.
  UVIEW\linux-options.txt (one line, optional) is added to the Linux start-up options, for example: nomodeset

WHAT'S INSIDE
  Linux and drivers are Alpine Linux packages; versions.txt lists them. Sources: https://pkgs.alpinelinux.org and
  https://gitlab.alpinelinux.org/alpine/aports. Licences of the other parts are in licenses.
