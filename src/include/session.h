#ifndef SYTEM_SESSION_H
#define SYTEM_SESSION_H
#include "gui_api.h"
#include "input.h"
#include "process.h"
#include <stdbool.h>

/*
 * The desktop session. /GUI/Desktop.bin starts it, /GUI/Core/Compositor.bin opens the display
 * and then receives all keyboard and mouse input. Exit to shell, or the end of either of
 * those two programs, stops every desktop process and returns the screen to text mode.
 */
int32_t session_start(void);
int32_t session_stop(void);
int32_t session_end(void);
void session_info(gui_info_t *info);
/* The screens of the desktop (gui_api.h); all zero while no compositor opened the display */
void session_screens(gui_screens_t *screens);
/* BOOT.CFG SCREENSIM=WIDTHxHEIGHT: a simulated second screen */
void session_simulate_screen(uint32_t width, uint32_t height, bool left);
bool session_active(void);
int32_t session_display_open(uint32_t width, uint32_t height);
int32_t session_display_present(uint32_t shm_id, const display_rect_t *rects, uint32_t count);
/* Passes an input event to the compositor; false when none is running. */
bool session_route_input(const input_event_t *event);
/* The process to run first whenever it is ready. */
process_t *session_compositor(void);
/* /GUI/Desktop.bin while a session runs, else 0 */
process_t *session_leader(void);
/* After S3: the compositor's last picture on the display again */
void session_redraw(void);
/* The display has another size now (video_firmware_resize, or GPU.DRV extended the desktop or
   ended it: igd_extended): the compositor opens it again */
void session_display_changed(bool tell);
/* GPUDEBUG.CFG's slow steps: a trace of the kernel's work for the compositor after it is told
   of a new display (session_trace_begin), lines "Trace: what a b c" in the system log */
void session_trace_begin(void);
bool session_tracing(void);
void session_trace(const char *what, uint32_t a, uint32_t b, uint32_t c);
/* GPU.DRV allowed page flipping: it starts now when the desktop runs (igd_flip_begin) */
void session_flip_allowed(void);
void session_process_exit(process_t *process);

#endif
