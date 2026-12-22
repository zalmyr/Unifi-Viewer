/* What the shared sources need when Linux is underneath instead of the firmware. */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef uint16_t CHAR16;                                                /* L"" with -fshort-wchar */
typedef const char *EFI_FILE_HANDLE;                                    /* folder the drive is mounted on; 0: none */
typedef uint16_t UINT16; typedef uint32_t UINT32; typedef uint64_t UINT64; typedef size_t UINTN;
uint64_t port_ms(void);

/* ---- start.c (part of main.c) ---- */
void plat_wake(void);                                                   /* from any thread: there is something to draw */
int plat_epoll(void);
void plat_restart(void);                                                /* starts only the viewer again */
void plat_basic_video(void);                                            /* restarts the PC without graphics drivers, if there were any */
int file_move(EFI_FILE_HANDLE root, const CHAR16 *from, const CHAR16 *to);
uint64_t drive_room(EFI_FILE_HANDLE root);                              /* free bytes */
size_t heap_used(void);
void plat_run(const char *const argv[], int wait);
extern char boot_disk[32], boot_part[32];                               /* sdb, sdb1 */
extern int graphics_ok;                                                 /* 0: the graphics chip kept getting stuck, so leave it alone */

/* ---- drm.c ---- */
void gfx_present(void);
int gfx_firmware(void);                                                 /* 1 when only the firmware's picture is available */

/* ---- hw.c ---- */
struct AVCodecContext; struct AVFrame;
int hw_init(void);
const char *hw_name(void);
void hw_attach(struct AVCodecContext *c);
typedef struct HwOut HwOut;
int hw_picture(HwOut **o, struct AVFrame *f, uint32_t *dst, int stride, int w, int h);     /* scaled, 0x00RRGGBB; stride in pixels */
void hw_out_free(HwOut **o);
void hw_stuck(void);
void hw_forget_trouble(void);

/* ---- net_linux.c (part of net.c) ---- */
const char *net_names(void);
