#!/bin/sh
# Linker used only by FFmpeg's configure tests: no libc, so anything undefined counts as missing.
exec clang --target=x86_64-unknown-windows -fuse-ld=lld -nostdlib -Wl,-subsystem:efi_application -Wl,-entry:main "$@"
