# New Viewport firmware

When Protect pushes a Viewport firmware, the viewer only takes over its version number. This checks whether a real Viewport on that version behaves differently.

```bash
tools/firmware/check.sh /tmp/viewport-firmware
```

It looks for a firmware newer than the one in `CHECKED`, downloads both from Ubiquiti, verifies them, and compares how the two apps talk to Protect. `report.txt` has the details. It takes about two minutes and needs Python, Java, Maven, `debugfs` and 9 GB of space.

After reading the report and changing the viewer if needed, put the new version in `CHECKED`.
