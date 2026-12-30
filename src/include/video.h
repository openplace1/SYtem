#ifndef SYTEM_VIDEO_H
#define SYTEM_VIDEO_H
#include <stdbool.h>
#include <stdint.h>

/* 256 glyphs, 8x16 pixels, one byte per row. */
#define VIDEO_FONT_SIZE 4096u

/* framebuffer is the visible page in the caller's memory; size counts the bytes mapped there,
   spare pages included. */
typedef struct video_info
{
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t bpp;
    uintptr_t framebuffer; /* an address: 64 bits on x86-64 (docs/PORT64.TXT) */
    uint32_t size;
} video_info_t;

void video_init(void);
/* Programs: only kl may switch modes; the framebuffer is mapped into the caller. */
bool video_open(uint32_t width, uint32_t height, video_info_t *info);
/* True when a Bochs/QEMU display adapter is present, or the firmware left a framebuffer (UEFI
   GOP): that one keeps its single mode, and the desktop gets it whatever size it asks for. */
bool video_available(void);
/* The desktop session: sets or changes the mode of a display the kernel owns and maps one page
   at DEVICE_BASE (info->framebuffer). Text output waits in a copy of the screen meanwhile. */
bool video_mode_kernel(uint32_t width, uint32_t height, video_info_t *info);
/* Puts the measured write speed of the display (with and without write-combining) into the
   system log once, when the desktop starts */
void video_log_speed(void);
/* The kernel's mapping of the firmware's framebuffer (the desktop's, page aligned) grows to
   bytes from its start, write-combining: the further buffers of page flipping behind it in the
   aperture (igd.c). False when it cannot; the one buffer stays mapped then. */
bool video_kernel_span(uint32_t bytes);
void video_close(void);
/* The extended desktop (igd_extend): the kernel's display mapping moves to physical (the
   aperture, through the GTT), write-combining, for a width x height buffer of pitch bytes a row;
   video_kernel_firmware maps the firmware's framebuffer again. False when the display is not
   the kernel's firmware framebuffer or the buffer is too big. */
bool video_kernel_buffer(uint64_t physical, uint32_t width, uint32_t height, uint32_t pitch, video_info_t *info);
void video_kernel_firmware(void);
/* A display driver made the firmware's framebuffer show another size from the same address
   (GPU.DRV: the panel's native mode); false when there is no such framebuffer, a kl program
   owns it or the new size does not fit. */
bool video_firmware_resize(uint32_t width, uint32_t height, uint32_t pitch);
/* After the wake-up from S3 */
void video_resume(void);
/* A Bochs/QEMU VBE adapter the kernel can set modes on (not only a firmware framebuffer) */
bool video_adapter(void);
/* Returns to text mode if the given process opened the graphics mode. */
void video_release(uint32_t pid);
bool video_font(uint8_t glyphs[VIDEO_FONT_SIZE]);
/* The VGA font saved at boot or, without one (UEFI), the built-in font; 0 when neither */
const uint8_t *video_text_font(void);
#endif
