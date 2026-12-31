#ifndef SYTEM_IGD_H
#define SYTEM_IGD_H
#include <stdbool.h>
#include <stdint.h>
#include "gpu_draw.h"
#include "gui_api.h"
#include "pci.h"

/* Intel HD Graphics of the Ironlake generation (Gen5: Pentium P6000, Core i3/i5 of 2010,
   8086:0046 in laptops and 8086:0042 in desktops), ROLE=DISPLAY in DRIVERS.CFG. The kernel
   maps the first MiB of the registers (BAR 0) and keeps them: the driver reads any of them and
   writes only those of the display (pipes, planes, panel fitter, transcoders, ports, display
   PLLs, panel power), GMBUS (the I2C buses of EDID) and the backlight PWM, never those of the
   rings, the GTT or the memory fences, which could make the chip write to memory. */

#define IGD_REGISTERS_SIZE (1024u * 1024u)

bool igd_supported(uint16_t vendor, uint16_t device);
/* True when reg may be written (a dword in one of the display windows) */
bool igd_writable(uint32_t reg);
bool igd_attach(const pci_device_t *device);
void igd_detach(void);
int32_t igd_read(uint32_t reg, uint32_t *value);
int32_t igd_write(uint32_t reg, uint32_t value);
/* page 0: vendor << 16 | device, the aperture (BAR 2) in MiB, the register bytes mapped, the
   graphics memory the firmware took (GGC) in MiB; page 1: the framebuffer the system draws
   on: its offset in the aperture (or ~0 when it is not there), width, height, pitch; page 2:
   the acceleration (below) */
int32_t igd_info(uint32_t page, uint32_t result[4]);

/* Page flipping (flip.h): GPU.DRV allows it (FLIP=ON); the kernel starts it when the desktop
   opens the display, if the firmware's framebuffer is the plane's surface and the GTT maps
   graphics memory (never RAM) for two more buffers behind it, and logs why not otherwise.
   igd_flip_present draws the changed rectangles into a buffer the screen does not show and
   makes it the plane's surface at the next vblank: 1 done, 0 not flipping, -1 flipping just
   stopped (the caller copies the whole image to the framebuffer, which is shown again).
   With accelerate (ACCEL=ON) the kernel also starts the render engine's ring after the
   buffers (gpu_ring.h) and lets the GPU copy what a buffer missed from the buffer drawn last.
   page 2 of igd_info: the acceleration's state (0 not tried, 1 on, 2 off after a failure,
   3 no room), its error (gpu_ring.h), the self-test's copy speed in MB/s and the share of
   pixels the GPU copied in percent. Page 3: how the GPU reads RAM the kernel maps into the GTT
   after the graphics memory (gtt_space.h), as the probe after the self-test found: 0 not at
   all, 1 uncached after clflush, 4 snooped; then MB/s snooped, uncached with clflush and of
   clflush alone (0 where it failed). With render (3D=ON) the kernel then starts the 3D pipeline
   (gpu_3d.h) and runs its self-test; page 4: its state (0 not tried, 1 works, 2 off after wrong
   pixels, 3 off after a hang, which also stops the ring), its error, the self-test's fill speed
   in MB/s and the number of the check that failed. When the GPU draws for programs (below),
   it also copies the frame's rectangles from the image (shared memory shm of the caller,
   through frames_of) into the buffer, and the processor only when that fails. */
void igd_flip_allow(bool allowed, bool accelerate, bool render);
/* G8 (gpu_recover.h, README: Grafika na GPU): with recovery on (RECOVER=ON in GPU.CFG) a hang
   while the GPU works does not leave it off: the processor draws everything, and after 2, 10
   and 60 s the kernel resets the render engine (GDSR), sets the ring up again and runs the
   self-test; three attempts at most since the start. page 2 of igd_info says 4 while it
   waits; page 11: bit 0 recovery on, bit 1 an attempt waits, bit 2 it gave up, then the hangs,
   attempts and attempts that brought the GPU back. igd_gpu_hang_test hangs the engine on
   purpose (a batch that jumps to itself); only with recovery on and the GPU at work. */
int32_t igd_gpu_recover(bool on);
int32_t igd_gpu_hang_test(void);
/* Drawing for programs (gpu_draw.h, stage G3), after the 3D self-test when the GPU reads RAM
   snooped and a test shows the processor sees what the GPU writes into RAM. frames_of finds
   the frames of a program's shared memory (shm_gpu_frames for the caller). igd_shm_gone
   unmaps freed shared memory from the GTT once the GPU is idle. Page 5 of igd_info: its state
   (0 not tried, 1 works, 2 no snooped RAM, 3 writes not seen, 4 hung), the MB/s of copies in
   RAM by the GPU and by the processor, requests drawn; page 6: the MB/s of fills by the GPU
   and by the processor, KiB and surfaces mapped now. */
typedef bool (*igd_frames_fn)(void *who, uint32_t shm, bool write, const uint32_t **frames, uint32_t *pages);
int32_t igd_gpu_draw(const gpu_draw_t *request, igd_frames_fn frames_of, void *who);
int32_t igd_gpu_info(uint32_t info[4]);
/* GPU.CFG DRAW=ALL: GPU_INFO tells programs to give the GPU all it can draw */
void igd_draw_everything(bool all);
/* GPU.CFG BLUR=OFF: the 3D pipeline neither tests nor offers its blur (GPU_HAS_BLUR) */
void igd_blur_off(bool off);
/* GPU.CFG LENS=OFF: the 3D pipeline neither tests nor offers the glass lens (GPU_HAS_LENS) */
void igd_lens_off(bool off);
/* A program's lens (gpu_draw.h, GPU_LENS), as igd_gpu_draw answers */
int32_t igd_gpu_lens(const gpu_lens_t *request, igd_frames_fn frames_of, void *who);
/* The GPU's clock (gpu_clock.h): mode GPU_CLOCK_AUTO, FAST or BIOS from GPU.CFG CLOCK=. Before
   the desktop opens it chooses how the clock starts; later it is the tick that slows an idle
   GPU down (GPU.DRV calls it every half second). igd_info page 7: state | mode << 8 |
   changes << 16; fast | slow << 8 | asked << 16 | in use << 24; kHz of fast and of slow. */
void igd_gpu_clock(uint32_t mode);
/* GPU.CFG RC6=ON: the render engine may sleep in RC6 while idle (gpu_ring.h accel_rc6_start),
   started once the acceleration runs and stopped with it. igd_info page 9: milliseconds since
   the last key or mouse event; RC6's state (0 off, 1 on, 2 failed) | 0x100 while it is set
   up; the ticks that found the engine asleep; all ticks since it went on. */
void igd_gpu_rc6(bool on);
/* BOOT.CFG GPUSIM=: 0 off, 1 the processor draws GPU requests without this GPU, 2 and programs give
   it all they can (gpu_sim.h) */
void igd_gpu_simulate(uint32_t mode);
void igd_shm_gone(uint32_t shm);
/* Mirroring on an external display (GPU.DRV started pipe B for it): on, plane B shows what
   plane A shows, with A's format and stride but not its palette, and every page flip moves
   both; a flip waits (up to 4 ms) while pipe B, whose vblank is its own, still shows the
   buffer drawn next. Off, plane B goes dark. PROCESS_INVALID when plane A is off, pipe B does
   not run or the flipping is on pipe B. igd_info page 8: on, the waits, the longest in 0.1 ms,
   whether the kernel flips. */
int32_t igd_mirror(bool on);
/* The extended desktop (GPU.DRV DISPLAY=EXTEND, gpu_extend.h): with on, pipe B runs in the
   monitor's width x height (the driver started it without the panel fitter) and the kernel
   puts both screens into one wide buffer of RAM mapped through the GTT; plane A shows its left
   part, plane B the part right of the panel. Page flipping and the mirror stop. Off, plane A
   shows the firmware's framebuffer again. PROCESS_INVALID when plane A or pipe B is off or the
   sizes do not fit, PROCESS_NO_MEMORY without the RAM or the GTT for it. The caller tells the
   session (session_display_changed). igd_info page 10: on, width << 16 | height, pages,
   failures. */
int32_t igd_extend(uint32_t layout, uint32_t width, uint32_t height, bool plane_a_off); /* 0 off, else EXTEND_* + 1 */
/* While the extended desktop is on: video gets the wide buffer and screens the screens' places
   in it (either may be 0); false while it is off */
struct video_info;
bool igd_extended(struct video_info *video, gui_screens_t *screens);
bool igd_flip_begin(void);
void igd_flip_stop(void);
bool igd_flipping(void);
int igd_flip_present(const uint8_t *image, uint32_t width, uint32_t height, const display_rect_t *rects,
                     uint32_t count, uint32_t shm, igd_frames_fn frames_of, void *who);

#endif
