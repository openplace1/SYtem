#include "runtime.h"
#include "gpu.h"
#include "gpu_api.h"
#include "gpu_extend.h"
#include "log_api.h"
#include "power_api.h"

/* GPU.DRV, the display driver of Intel HD Graphics (Ironlake): see gpu_core.c for what it does
   and README (Sterownik grafiki Intel). The registers go through the kernel, which lets it
   write only those of the display (igd.c). */

#define REPORT_PATH "/SYSTEM/GPU.TXT"
#define SETTINGS_PATH "/SYSTEM/GPU.CFG"
#define REPORT_CAPACITY 24576u
#define SAVE_DELAY_MS 1500u
#define CONFIRM_FRAMES 100u

static uint32_t result[4];
static char report[REPORT_CAPACITY];
static char *report_end = report;
static uint32_t level = 80; /* LEVEL= */
/* MODESET=, FLIP=, ACCEL= and 3D= are ON unless GPU.CFG says OFF; DRAW=ALL gives the GPU all it
   can draw (programs otherwise give it what it is faster at); saving keeps only lines the file had */
static bool modeset = true, modeset_written;
static bool flip = true, flip_written;
static bool accel = true, accel_written;
static bool render3d = true, render3d_written;
static bool draw_all, draw_written;
static bool blur = true, blur_written; /* BLUR=OFF: no blur on the GPU (G4b) */
static bool lens = true, lens_written; /* LENS=OFF: no glass lens on the GPU (G4c) */
static uint32_t clock_mode, clock_written; /* CLOCK=AUTO (0), FAST (1) or BIOS (2) */
static uint32_t clock_at;
#define CLOCK_TICK_MS 500u
static uint32_t screens_mode; /* DISPLAY=MIRROR (0), EXTERNAL (1) or LAPTOP (2) */
static bool screens_written, screens_on;
static bool detect = true, detect_written; /* DETECT=OFF: no looking for a monitor at all */
static bool accel_told; /* the acceleration's state is in the report */
/* power saving (gpu_api.h): SCREENOFF= minutes (10, 0 never), DIM=OFF, LID=NOTHING, RC6=ON */
static uint32_t screen_off = 10;
static bool screen_off_written;
static bool dim = true, dim_written;
static uint32_t lid_action = GPU_LID_SCREEN_OFF;
static bool lid_written;
static bool rc6, rc6_written;
static bool recover = true, recover_written; /* RECOVER=ON (default): the kernel brings the GPU back after a hang (G8) */
static bool backlight_ok;
/* the panel's EDID (its GMBUS pin), for when the panel becomes the second screen */
static uint8_t panel_edid[128];
static gpu_edid_t panel_parsed;
static bool panel_parsed_ok;
static bool dirty;
static uint32_t dirty_at;

static uint32_t reg_read(uint32_t reg)
{
    uint32_t answer[4];
    return app_api->driver_device(DRIVER_DEVICE_GPU_READ, reg, 0, answer) == 0 ? answer[0] : 0xFFFFFFFFu;
}

static void reg_write(uint32_t reg, uint32_t value)
{
    uint32_t answer[4];
    (void)app_api->driver_device(DRIVER_DEVICE_GPU_WRITE, reg, value, answer);
}

static void pause_ms(void)
{
    app_api->sleep(1);
}

static uint32_t clock_ms(void)
{
    return app_api->milliseconds();
}

static const gpu_ops_t ops = {reg_read, reg_write, pause_ms, clock_ms};

static void line(const char *text)
{
    unsigned length = 0;
    while (text[length])
        ++length;
    if (report_end + length + 2 >= report + REPORT_CAPACITY)
        return;
    report_end = gpu_text(report_end, text);
    report_end = gpu_text(report_end, "\n");
}

static void log_line(const char *text)
{
    line(text);
    (void)app_api->log(LOG_ADD, (uintptr_t)text, 0);
}

static bool same_start(const char *text, const char *start)
{
    while (*start)
        if (*text++ != *start++)
            return false;
    return true;
}

static void load_settings(void)
{
    static char text[2048]; /* the file with its comments: a smaller buffer made read_file refuse it */
    uint32_t size = 0;
    if (app_api->read_file(SETTINGS_PATH, (uint8_t *)text, sizeof(text) - 1, &size) != FAT32_OK)
        return;
    text[size] = '\0';
    for (char *p = text; *p;)
    {
        if (same_start(p, "LEVEL="))
        {
            uint32_t value = 0;
            for (p += 6; *p >= '0' && *p <= '9'; ++p)
                value = value * 10u + (uint32_t)(*p - '0');
            if (value <= 100u)
                level = value;
        }
        else if (same_start(p, "MODESET="))
        {
            modeset = !same_start(p + 8, "OFF");
            modeset_written = true;
        }
        else if (same_start(p, "FLIP="))
        {
            flip = !same_start(p + 5, "OFF");
            flip_written = true;
        }
        else if (same_start(p, "ACCEL="))
        {
            accel = !same_start(p + 6, "OFF");
            accel_written = true;
        }
        else if (same_start(p, "3D="))
        {
            render3d = !same_start(p + 3, "OFF");
            render3d_written = true;
        }
        else if (same_start(p, "DRAW="))
        {
            draw_all = same_start(p + 5, "ALL");
            draw_written = true;
        }
        else if (same_start(p, "LENS="))
        {
            lens = !same_start(p + 5, "OFF");
            lens_written = true;
        }
        else if (same_start(p, "BLUR="))
        {
            blur = !same_start(p + 5, "OFF");
            blur_written = true;
        }
        else if (same_start(p, "DISPLAY="))
        {
            screens_mode = same_start(p + 8, "EXTERNAL")     ? GPU_SCREENS_EXTERNAL
                           : same_start(p + 8, "LAPTOP")     ? GPU_SCREENS_LAPTOP
                           : same_start(p + 8, "EXTENDLEFT") ? GPU_SCREENS_EXTEND_LEFT
                           : same_start(p + 8, "EXTEND")     ? GPU_SCREENS_EXTEND
                                                             : GPU_SCREENS_MIRROR;
            screens_written = true;
        }
        else if (same_start(p, "DETECT="))
        {
            detect = !same_start(p + 7, "OFF");
            detect_written = true;
        }
        else if (same_start(p, "SCREENOFF="))
        {
            uint32_t value = 0;
            for (char *q = p + 10; *q >= '0' && *q <= '9'; ++q)
                value = value * 10u + (uint32_t)(*q - '0');
            if (value <= 240u)
                screen_off = value;
            screen_off_written = true;
        }
        else if (same_start(p, "DIM="))
        {
            dim = !same_start(p + 4, "OFF");
            dim_written = true;
        }
        else if (same_start(p, "LID="))
        {
            lid_action = same_start(p + 4, "NOTHING") ? GPU_LID_NOTHING : GPU_LID_SCREEN_OFF;
            lid_written = true;
        }
        else if (same_start(p, "RC6="))
        {
            rc6 = same_start(p + 4, "ON");
            rc6_written = true;
        }
        else if (same_start(p, "RECOVER="))
        {
            recover = !same_start(p + 8, "OFF");
            recover_written = true;
        }
        else if (same_start(p, "CLOCK="))
        {
            clock_mode = same_start(p + 6, "FAST") ? 1u : same_start(p + 6, "BIOS") ? 2u : 0u;
            clock_written = true;
        }
        while (*p && *p != '\n')
            ++p;
        while (*p == '\n' || *p == '\r')
            ++p;
    }
}

static void save_settings(void)
{
    static char text[2048];
    char *out = gpu_text(text, "# GPU.DRV: backlight level 5 to 100; MODESET=OFF keeps the firmware's mode, "
                               "FLIP=OFF copies frames without page flipping, ACCEL=OFF without the GPU's copies, "
                               "3D=OFF without the 3D pipeline, DRAW=ALL the GPU draws all it can, also where "
                               "the processor is faster (DRAW=FASTER), BLUR=OFF glass is blurred by the processor only, LENS=OFF its lens too\n"
                               "# CLOCK=AUTO the GPU's clock is fastest while it draws and slowest when idle, "
                               "FAST always fastest, BIOS as the firmware left it\n"
                               "# DISPLAY=MIRROR a monitor on VGA or HDMI shows the desktop too, EXTERNAL only the "
                               "monitor at its own size (the panel is off while it shows), LAPTOP only the panel, EXTEND one "
                               "desktop over both (the monitor right of the panel), EXTENDLEFT the monitor left of it; DETECT=OFF never "
                               "looks for a monitor\n"
                               "# SCREENOFF= minutes without a key or mouse before the screens go dark (0 never), "
                               "DIM=OFF keeps the backlight on battery, LID=NOTHING keeps the panel on with the lid "
                               "closed, RC6=ON lets the GPU sleep while idle (experimental)\n"
                               "# RECOVER=OFF leaves the GPU off after a hang; by default the kernel resets the render engine and "
                               "starts the GPU again, up to three times (/Tests/RECOVER.BIN tries it)\n");
    out = gpu_text(gpu_number(gpu_text(out, "LEVEL="), level), "\n");
    if (modeset_written)
        out = gpu_text(out, modeset ? "MODESET=ON\n" : "MODESET=OFF\n");
    if (flip_written)
        out = gpu_text(out, flip ? "FLIP=ON\n" : "FLIP=OFF\n");
    if (accel_written)
        out = gpu_text(out, accel ? "ACCEL=ON\n" : "ACCEL=OFF\n");
    if (render3d_written)
        out = gpu_text(out, render3d ? "3D=ON\n" : "3D=OFF\n");
    if (draw_written)
        out = gpu_text(out, draw_all ? "DRAW=ALL\n" : "DRAW=FASTER\n");
    if (blur_written)
        out = gpu_text(out, blur ? "BLUR=ON\n" : "BLUR=OFF\n");
    if (lens_written)
        out = gpu_text(out, lens ? "LENS=ON\n" : "LENS=OFF\n");
    if (clock_written)
        out = gpu_text(out, clock_mode == 1u ? "CLOCK=FAST\n" : clock_mode == 2u ? "CLOCK=BIOS\n" : "CLOCK=AUTO\n");
    if (detect_written)
        out = gpu_text(out, detect ? "DETECT=ON\n" : "DETECT=OFF\n");
    if (screen_off_written)
        out = gpu_text(gpu_number(gpu_text(out, "SCREENOFF="), screen_off), "\n");
    if (dim_written)
        out = gpu_text(out, dim ? "DIM=ON\n" : "DIM=OFF\n");
    if (lid_written)
        out = gpu_text(out, lid_action == GPU_LID_NOTHING ? "LID=NOTHING\n" : "LID=OFF\n");
    if (rc6_written)
        out = gpu_text(out, rc6 ? "RC6=ON\n" : "RC6=OFF\n");
    if (recover_written)
        out = gpu_text(out, recover ? "RECOVER=ON\n" : "RECOVER=OFF\n");
    if (screens_written)
        out = gpu_text(out, screens_mode == GPU_SCREENS_EXTERNAL ? "DISPLAY=EXTERNAL\n"
                            : screens_mode == GPU_SCREENS_EXTEND_LEFT ? "DISPLAY=EXTENDLEFT\n"
                            : screens_mode == GPU_SCREENS_LAPTOP ? "DISPLAY=LAPTOP\n"
                            : screens_mode == GPU_SCREENS_EXTEND ? "DISPLAY=EXTEND\n"
                                                                 : "DISPLAY=MIRROR\n");
    (void)app_api->write_file(SETTINGS_PATH, (const uint8_t *)text, (uint32_t)(out - text));
    dirty = false;
}

/* The chip, the registers and the displays on GMBUS, into the report and the log */
static void survey(void)
{
    char text[200];
    (void)app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 0, 0, result);
    char *out = gpu_hex(gpu_text(text, "Intel HD Graphics (Ironlake) 8086:"), result[0] & 0xFFFFu, 4);
    out = gpu_number(gpu_text(out, ", aperture "), result[1]);
    out = gpu_number(gpu_text(out, " MiB, stolen memory "), result[3]);
    gpu_text(out, " MiB");
    log_line(text);
    (void)app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 1, 0, result);
    out = gpu_number(gpu_text(text, "Framebuffer of the firmware: "), result[1]);
    out = gpu_number(gpu_text(out, "x"), result[2]);
    out = gpu_number(gpu_text(out, ", pitch "), result[3]);
    if (result[0] != ~0u)
        gpu_hex(gpu_text(out, ", at aperture offset 0x"), result[0], 8);
    else
        gpu_text(out, ", not in the aperture");
    log_line(text);
    line("");
    line("Registers:");
    unsigned count;
    const gpu_named_t *regs = gpu_named(&count);
    for (unsigned i = 0; i < count; ++i)
    {
        out = gpu_text(text, regs[i].name);
        out = gpu_hex(gpu_text(out, " (0x"), regs[i].reg, 5);
        gpu_hex(gpu_text(out, ") = 0x"), reg_read(regs[i].reg), 8);
        line(text);
    }
    line("");
    for (uint32_t pipe = 0; pipe < 2; ++pipe)
    {
        gpu_pipe_t mode;
        gpu_pipe_mode(&ops, pipe, &mode);
        out = gpu_text(text, pipe ? "Pipe B: " : "Pipe A: ");
        if (!mode.active)
        {
            gpu_text(out, "off");
            log_line(text);
            continue;
        }
        out = gpu_number(out, mode.width);
        out = gpu_number(gpu_text(out, "x"), mode.height);
        out = gpu_number(gpu_text(out, " (totals "), mode.htotal);
        out = gpu_number(gpu_text(out, "x"), mode.vtotal);
        out = gpu_number(gpu_text(out, "), source "), mode.source_width);
        out = gpu_number(gpu_text(out, "x"), mode.source_height);
        out = gpu_text(out, mode.fitted ? ", panel fitter on" : ", panel fitter off");
        out = gpu_number(gpu_text(out, ", stride "), mode.stride);
        gpu_hex(gpu_text(out, ", surface 0x"), mode.surface, 8);
        log_line(text);
    }
    line("");
    unsigned pin_count;
    const gpu_pin_t *pins = gpu_pins(&pin_count);
    for (unsigned i = 0; i < pin_count; ++i)
    {
        static uint8_t edid[256];
        if (!gpu_gmbus_read(&ops, pins[i].pin, 0, edid, 128))
        {
            gpu_text(gpu_text(text, pins[i].name), ": no display answers");
            log_line(text);
            continue;
        }
        gpu_edid_t parsed;
        if (pins[i].pin == gpu_port_pin(GPU_PORT_LVDS) && gpu_edid_parse(edid, &panel_parsed))
        {
            panel_parsed_ok = true;
            for (unsigned b = 0; b < 128; ++b)
                panel_edid[b] = edid[b];
        }
        if (!gpu_edid_parse(edid, &parsed))
        {
            gpu_text(gpu_text(text, pins[i].name), ": the EDID is damaged");
            log_line(text);
        }
        else
        {
            gpu_edid_line(text, pins[i].name, &parsed);
            log_line(text);
        }
        uint32_t blocks = parsed.extensions && gpu_gmbus_read(&ops, pins[i].pin, 128, edid + 128, 128) ? 2 : 1;
        for (uint32_t row = 0; row < blocks * 8; ++row)
        {
            out = gpu_text(text, "  ");
            for (uint32_t b = 0; b < 16; ++b)
                out = gpu_text(gpu_hex(out, edid[row * 16 + b], 2), " ");
            line(text);
        }
    }
    uint32_t maximum, duty;
    backlight_ok = gpu_backlight(&ops, &maximum, &duty);
    out = gpu_text(text, "Backlight: ");
    if (backlight_ok)
    {
        out = gpu_number(gpu_text(out, "PWM period "), maximum);
        out = gpu_number(gpu_text(out, ", duty "), duty);
        gpu_text(gpu_number(gpu_text(out, " ("), gpu_backlight_percent(&ops)), "%)");
    }
    else
        gpu_text(out, "no PWM period set (BLC_PWM_PCH_CTL2), not controlled here");
    log_line(text);
}

/* MODESET=ON: the panel's native size when the firmware scaled a smaller mode onto it */
static void native_mode(void)
{
    char text[160];
    (void)app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 0, 0, result);
    uint32_t aperture = result[1];
    (void)app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 1, 0, result);
    uint32_t offset = result[0];
    for (uint32_t pipe = 0; pipe < 2; ++pipe)
    {
        gpu_pipe_t mode;
        gpu_plan_t plan;
        gpu_pipe_mode(&ops, pipe, &mode);
        if (offset == ~0u || !gpu_native_plan(&mode, aperture, offset, &plan))
            continue;
        uint32_t saved[GPU_SAVED];
        gpu_native_save(&ops, pipe, saved);
        gpu_native_apply(&ops, pipe, &plan);
        if (!gpu_pipe_runs(&ops, pipe, CONFIRM_FRAMES) ||
            app_api->driver_device(DRIVER_DEVICE_GPU_RESIZE, plan.width << 16 | plan.height, plan.stride, result) != 0)
        {
            gpu_native_restore(&ops, pipe, saved);
            log_line("Native mode: the pipe did not take it; the firmware's mode is back");
            return;
        }
        char *out = gpu_number(gpu_text(text, "Native mode: "), plan.width);
        out = gpu_number(gpu_text(out, "x"), plan.height);
        gpu_text(gpu_text(out, pipe ? " on pipe B" : " on pipe A"), ", the panel fitter is off");
        log_line(text);
        return;
    }
    log_line("Native mode: no pipe scales a smaller mode onto its display; nothing to do");
}

static void backlight_apply(void);

/* A monitor at start-up: the firmware gave pipe A to it, in a size of its own choosing, and left
   the panel dark. The panel goes back on pipe A at its native size, so the monitor becomes the
   second screen as when it is plugged in later (mirror, extend or alone, as Settings say). If
   the panel does not start, the monitor gets pipe A back as the firmware had it. */
static bool panel_back_to_a(uint32_t monitor)
{
    char text[200];
    (void)app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 0, 0, result);
    uint64_t aperture = (uint64_t)result[1] << 20;
    (void)app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 1, 0, result);
    uint32_t offset = result[0];
    const gpu_mode_t *m = &panel_parsed.mode;
    uint32_t stride = (m->width * 4u + 63u) & ~63u;
    gpu_output_t firmware;
    if (offset == ~0u || (uint64_t)offset + (uint64_t)stride * m->height > aperture ||
        !gpu_output_of_pipe_a(&ops, monitor, &firmware))
    {
        log_line("Screens: the panel stays dark at start-up (no room for its size, or the firmware's mode is not known)");
        return false;
    }
    uint32_t plane = reg_read(DSPACNTR), old_stride = reg_read(DSPASTRIDE), surface = reg_read(DSPASURF);
    /* the plane off while its pipe changes (Linux's order) */
    reg_write(DSPACNTR, plane & ~DISPLAY_PLANE_ENABLE);
    reg_write(DSPASURF, surface);
    gpu_output_t panel = {.port = GPU_PORT_LVDS,
                          .mode = *m,
                          .clock_khz = panel_parsed.clock_khz,
                          .source_width = m->width,
                          .source_height = m->height,
                          .lvds_channels = gpu_lvds_channels(reg_read(PCH_LVDS)),
                          .pipe_a = true};
    gpu_output_state_t state;
    uint32_t error = gpu_output_enable(&ops, &panel, &state);
    if (!error)
    {
        reg_write(DSPASTRIDE, stride);
        reg_write(DSPALINOFF, 0);
        reg_write(DSPATILEOFF, 0);
        reg_write(DSPACNTR, plane | DISPLAY_PLANE_ENABLE);
        reg_write(DSPASURF, surface);
        if (app_api->driver_device(DRIVER_DEVICE_GPU_RESIZE, m->width << 16 | m->height, stride, result) == 0)
        {
            char *out = gpu_text(gpu_text(text, "Screens: the monitor on "), gpu_port_name(monitor));
            out = gpu_number(gpu_text(out, " had pipe A at start-up; the laptop's panel has it again, "), m->width);
            out = gpu_number(gpu_text(out, "x"), m->height);
            gpu_text(gpu_number(gpu_text(out, " in "), state.took_ms), " ms; the monitor becomes the second screen");
            log_line(text);
            backlight_apply();
            return true;
        }
        error = GPU_OUTPUT_BUSY;
        gpu_output_disable(&ops, &state);
    }
    char *out = gpu_text(gpu_text(text, "Screens: the panel did not start on pipe A ("), gpu_output_error(error));
    log_line(gpu_text(out, "); the monitor gets it back"));
    gpu_output_state_t back;
    error = gpu_output_enable(&ops, &firmware, &back);
    reg_write(DSPASTRIDE, old_stride);
    reg_write(DSPACNTR, plane);
    reg_write(DSPASURF, surface);
    if (error)
    {
        out = gpu_text(gpu_text(gpu_text(text, "Screens: the monitor on "), gpu_port_name(monitor)), " did not start again: ");
        log_line(gpu_text(out, gpu_output_error(error)));
    }
    return false;
}

/* Once the kernel knows (the desktop opened), the acceleration's state goes into the report */
#define ACCEL_LOOK_MS 2000u
static void tell_accel(void)
{
    uint32_t state[4];
    if (app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 2, 0, state) != 0 || !state[0])
        return;
    char text[160];
    if (state[0] == 1)
        gpu_text(gpu_number(gpu_text(text, "2D acceleration: on; the self-test copies "), state[2]),
                 " MB/s in graphics memory");
    else if (state[0] == 2)
        gpu_text(gpu_number(gpu_text(text, "2D acceleration: off after a failure (error "), state[1]),
                 "; /SYSTEM/LOG.TXT has the engine's registers)");
    else
        gpu_text(text, "2D acceleration: off, no checked graphics memory after the flipping buffers");
    log_line(text);
    uint32_t ram[4];
    if (state[0] == 1 && app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 3, 0, ram) == 0)
    {
        char *out = gpu_text(text, "RAM for the GPU: ");
        out = gpu_text(out, ram[0] == 4 ? "snooped" : ram[0] == 1 ? "uncached after clflush" : "not used");
        out = gpu_number(gpu_text(out, " (snooped "), ram[1]);
        out = gpu_number(gpu_text(out, " MB/s, uncached after clflush "), ram[2]);
        gpu_text(gpu_number(gpu_text(out, " MB/s, clflush "), ram[3]), " MB/s; 0 means it failed)");
        log_line(text);
    }
    uint32_t r3d[4];
    if (render3d && app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 4, 0, r3d) == 0 && r3d[0])
    {
        if (r3d[0] == 1)
            gpu_text(gpu_number(gpu_text(text, "3D pipeline: works; its self-test fills "), r3d[2]), " MB/s");
        else if (r3d[0] == 2)
            gpu_text(gpu_number(gpu_text(gpu_number(gpu_text(text, "3D pipeline: off, wrong pixels (error "), r3d[1]),
                                         ", check "), r3d[3]), "; /SYSTEM/LOG.TXT has the pixel)");
        else
            gpu_text(text, "3D pipeline: off, its self-test hung (/SYSTEM/LOG.TXT has the engine's registers)");
        log_line(text);
    }
    else if (!render3d && accel)
        log_line("3D pipeline: off (3D=OFF in /SYSTEM/GPU.CFG)");
    uint32_t draw[4], fills[4];
    if (render3d && app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 5, 0, draw) == 0 && draw[0] &&
        app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 6, 0, fills) == 0)
    {
        static const char *const why[] = {"", "", "off, the GPU does not read RAM snooped",
                                          "off, the processor did not see the GPU's writes (/SYSTEM/LOG.TXT has the pixel)",
                                          "off, the GPU hung writing RAM"};
        if (draw[0] == 1)
        {
            char *out = gpu_number(gpu_text(text, "GPU drawing: on; in RAM it copies "), draw[1]);
            out = gpu_number(gpu_text(out, " MB/s (the processor "), draw[2]);
            out = gpu_number(gpu_text(out, "), fills "), fills[0]);
            out = gpu_text(gpu_number(gpu_text(out, " MB/s (the processor "), fills[1]), ")");
            gpu_text(out, draw_all ? "; DRAW=ALL: programs give it all it can draw" : "; programs give it what it is faster at");
        }
        else
            gpu_text(gpu_text(text, "GPU drawing: "), why[draw[0] < 5 ? draw[0] : 4]);
        log_line(text);
    }
    uint32_t clock[4];
    if (accel && app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 7, 0, clock) == 0)
    {
        uint32_t state = clock[0] & 0xFFu;
        if (state == 1)
        {
            char *out = gpu_number(gpu_text(text, "GPU clock: P"), clock[1] & 0xFFu);
            out = gpu_number(gpu_text(out, " ("), (clock[2] + 500u) / 1000u);
            out = gpu_number(gpu_text(out, " MHz) fastest to P"), clock[1] >> 8 & 0xFFu);
            out = gpu_number(gpu_text(out, " ("), (clock[3] + 500u) / 1000u);
            out = gpu_number(gpu_text(out, " MHz) slowest, now P"), clock[1] >> 24);
            gpu_text(out, clock_mode == 1u ? "; CLOCK=FAST" : "; CLOCK=AUTO: fastest while drawing");
        }
        else
            gpu_text(text, clock_mode == 2u ? "GPU clock: as the firmware left it (CLOCK=BIOS)"
                                            : "GPU clock: as the firmware left it (/SYSTEM/LOG.TXT says why)");
        log_line(text);
    }
    (void)app_api->write_file(REPORT_PATH, (const uint8_t *)report, (uint32_t)(report_end - report));
    accel_told = true;
}

/* ------------------------------------------------------------------ the second screen */

/* A monitor on VGA or HDMI: GPU.DRV looks every few seconds whether one answers on their
   GMBUS pins; one that does gets pipe B in its own preferred mode, and the kernel shows the
   desktop on pipe B's plane (mirroring, gpu_output.c, igd_mirror). DISPLAY=EXTERNAL turns the
   panel off while the monitor shows it; LAPTOP leaves the monitor dark. A monitor that goes
   away gives the panel back. */
#define SCREENS_LOOK_MS 3000u
#define SCREENS_GONE_LOOKS 2u /* misses in a row before a monitor counts as gone */
#define SCREENS_EDID_LOOKS 5u
#define SCREENS_LONG_LOOK_MS 100u
static const uint32_t screen_ports[] = {GPU_PORT_HDMIB, GPU_PORT_HDMIC, GPU_PORT_HDMID, GPU_PORT_VGA};
static uint32_t ports_present; /* gpu_ports_present: only these are looked at */
static struct
{
    uint32_t port;        /* where the monitor answers, GPU_PORT_NONE when none does */
    uint8_t edid[128];
    gpu_edid_t parsed;
    bool parsed_ok;
    uint32_t misses, edid_looks;
    uint32_t state, error;
    uint32_t source; /* PIPEASRC the mirror was made for */
    bool tried;      /* this monitor was tried in this mode (no retries after a failure) */
    bool panel_off;  /* the panel was turned off for DISPLAY=EXTERNAL */
    bool extended;   /* DISPLAY=EXTEND or EXTENDLEFT: the kernel shows one desktop over both screens,
                        or EXTERNAL: the desktop in the monitor's own size on it alone */
    uint32_t layout; /* DRIVER_DEVICE_GPU_EXTEND's a while extended: EXTEND_* + 1 */
    gpu_output_state_t output;
    uint32_t look_at;
    /* The firmware gave pipe A to a monitor (it was there at the start) and left the panel
       dark: the panel is the second screen, on pipe B (LVDS), and monitor_port is the
       monitor's port, turned off for DISPLAY=LAPTOP (monitor_value puts it back) */
    bool panel_second;
    uint32_t monitor_port, monitor_value;
    bool monitor_off;
} screen;

static void write_report(void)
{
    (void)app_api->write_file(REPORT_PATH, (const uint8_t *)report, (uint32_t)(report_end - report));
}

static void panel_on(void)
{
    if (!screen.panel_off)
        return;
    screen.panel_off = false;
    log_line(gpu_panel_power(&ops, true) ? "Second screen: the panel is on again"
                                         : "Second screen: the panel was turned on but does not say it is on");
}

/* /SYSTEM/GPUDEBUG.CFG, for tests on hardware, read at each start and stop of a second screen:
   SLOW logs each step and waits 3 s after it, so that remote access fetches the log before a
   step that freezes the machine; PLANEAOFF turns plane A off for the monitor alone; PANELON
   leaves the panel powered then */
#define DEBUG_PATH "/SYSTEM/GPUDEBUG.CFG"
#define DEBUG_WAIT_MS 3000u
#define DEBUG_WATCH_S 10u
static bool debug_slow, debug_plane_off, debug_panel_on, debug_no_gpu;

static bool has_word(const char *text, const char *word)
{
    for (; *text; ++text)
        if (same_start(text, word))
            return true;
    return false;
}

static void debug_load(void)
{
    static char text[256];
    uint32_t size = 0;
    debug_slow = debug_plane_off = debug_panel_on = debug_no_gpu = false;
    if (app_api->read_file(DEBUG_PATH, (uint8_t *)text, sizeof(text) - 1, &size) != FAT32_OK)
        return;
    text[size] = '\0';
    debug_slow = has_word(text, "SLOW");
    debug_plane_off = has_word(text, "PLANEAOFF");
    debug_panel_on = has_word(text, "PANELON");
    debug_no_gpu = has_word(text, "NOGPU");
    log_line(debug_slow ? "Debug: GPUDEBUG.CFG, slow steps" : "Debug: GPUDEBUG.CFG");
}

static void debug_step(const char *what)
{
    if (!debug_slow)
        return;
    char text[160];
    gpu_text(gpu_text(text, "Debug: "), what);
    log_line(text);
    app_api->sleep(DEBUG_WAIT_MS);
}

/* Slow steps after a change that froze the laptop: a line every second, so the last line
   fetched over remote access says how long it lived */
static void debug_watch(const char *what)
{
    if (!debug_slow)
        return;
    for (uint32_t second = 1; second <= DEBUG_WATCH_S; ++second)
    {
        app_api->sleep(1000);
        char text[160];
        gpu_text(gpu_number(gpu_text(gpu_text(gpu_text(text, "Debug: "), what), ", still running after "), second), " s");
        log_line(text);
    }
}

static void screen_stop(void)
{
    debug_load();
    debug_step("the second screen stops; the panel on first");
    panel_on();
    if (screen.extended)
    {
        debug_step("the kernel's layout goes off");
        (void)app_api->driver_device(DRIVER_DEVICE_GPU_EXTEND, 0, 0, result);
        screen.extended = false;
        log_line("Second screen: the extended desktop is off");
    }
    if (screen.output.on)
    {
        debug_step("the mirror goes off, then pipe B");
        (void)app_api->driver_device(DRIVER_DEVICE_GPU_MIRROR, 0, 0, result);
        gpu_output_disable(&ops, &screen.output);
        log_line("Second screen: pipe B is off");
    }
}

static uint32_t millihertz(const gpu_edid_t *e)
{
    uint64_t pixels = (uint64_t)(e->mode.width + e->mode.hblank) * (e->mode.height + e->mode.vblank);
    return pixels ? (uint32_t)((uint64_t)e->clock_khz * 1000000u / pixels) : 0;
}

/* The monitor of pipe A, off for DISPLAY=LAPTOP when the panel is the second screen and
   shows the desktop; on again otherwise */
static void monitor_power(bool on)
{
    uint32_t reg = gpu_port_register(screen.monitor_port);
    if (!reg || on != screen.monitor_off)
        return;
    uint32_t enable = screen.monitor_port == GPU_PORT_VGA ? ADPA_DAC_ENABLE : HDMI_ENABLE;
    uint32_t value = on ? screen.monitor_value : screen.monitor_value & ~enable;
    reg_write(reg, value);
    reg_write(reg, value); /* twice: Ironlake may drop the first write */
    screen.monitor_off = !on;
    char text[120];
    gpu_text(gpu_text(gpu_text(text, "Second screen: the monitor on "), gpu_port_name(screen.monitor_port)),
             on ? " is on again" : " is off (only the laptop's panel)");
    log_line(text);
}

/* The kernel's layout for the desktop in the monitor's own size: EXTEND_* + 1, 0 for a mirror */
static uint32_t own_layout(uint32_t mode)
{
    return mode == GPU_SCREENS_EXTEND        ? EXTEND_RIGHT + 1u
           : mode == GPU_SCREENS_EXTEND_LEFT ? EXTEND_LEFT + 1u
           : mode == GPU_SCREENS_EXTERNAL    ? EXTEND_MONITOR + 1u
                                             : 0u;
}

static void panel_off(void)
{
    if (screen.panel_off)
        return;
    screen.panel_off = true;
    log_line(gpu_panel_power(&ops, false) ? "Second screen: the panel is off while the monitor shows the desktop"
                                          : "Second screen: the panel was turned off but does not say it is off");
}

/* Starts the mirror on the monitor found, or keeps it dark (LAPTOP) */
static void screen_start(void)
{
    char text[200];
    screen.tried = true;
    screen.error = 0;
    /* the panel as the second screen: EXTERNAL keeps it dark, the others light it */
    if (screen.panel_second ? screens_mode == GPU_SCREENS_EXTERNAL : screens_mode == GPU_SCREENS_LAPTOP)
    {
        screen.state = GPU_SCREEN_IDLE;
        log_line(screen.panel_second ? "Second screen: the laptop's panel stays dark (DISPLAY=EXTERNAL in /SYSTEM/GPU.CFG)"
                                     : "Second screen: not used (DISPLAY=LAPTOP in /SYSTEM/GPU.CFG)");
        return;
    }
    gpu_pipe_t panel;
    gpu_pipe_mode(&ops, 0, &panel);
    gpu_output_t output = {.port = screen.port,
                           .mode = screen.parsed.mode,
                           .clock_khz = screen.parsed.clock_khz,
                           .source_width = panel.source_width,
                           .source_height = panel.source_height,
                           .lvds_channels = gpu_lvds_channels(reg_read(PCH_LVDS))};
    screen.source = reg_read(PIPEASRC);
    uint32_t error = !panel.active || !panel.plane ? GPU_OUTPUT_BUSY
                     : !screen.parsed_ok           ? GPU_OUTPUT_MODE
                                                   : 0;
    /* EXTEND, EXTENDLEFT and EXTERNAL: pipe B in the monitor's own size, no panel fitter; the
       kernel puts the desktop over both, or on the monitor alone at its size. Where it cannot,
       the monitor mirrors the panel (scaled) as with MIRROR. */
    uint32_t layout = own_layout(screens_mode);
    if (!error && layout && !screen.panel_second)
    {
        gpu_output_t own = output;
        own.source_width = output.mode.width;
        own.source_height = output.mode.height;
        debug_load();
        debug_step("pipe B starts in the monitor's size");
        if (gpu_output_enable(&ops, &own, &screen.output) == 0)
        {
            debug_step(debug_plane_off ? "pipe B runs; the kernel's layout next, plane A off" : "pipe B runs; the kernel's layout next");
            uint32_t asked = layout | (debug_plane_off ? 0x100u : 0u) | (debug_slow ? 0x200u : 0u);
            int32_t done = app_api->driver_device(DRIVER_DEVICE_GPU_EXTEND, asked,
                                                  own.source_width << 16 | own.source_height, result);
            debug_step(done == 0 ? "the kernel's layout is on" : "the kernel refused the layout");
            debug_watch("the kernel's layout");
            if (debug_no_gpu)
            {
                /* the GPU draws nothing for programs and copies nothing until the next start */
                (void)app_api->driver_device(DRIVER_DEVICE_GPU_FLIP, 1u | (recover ? 64u : 0u), 0, result);
                debug_step("the GPU's drawing for programs and its copies are off (NOGPU)");
            }
            if (debug_slow)
            {
                debug_step("the compositor is told next");
                (void)app_api->driver_device(DRIVER_DEVICE_GPU_EXTEND, 0x200u, 0, result);
                debug_step("the compositor was told");
                debug_watch("the compositor's new size");
            }
            if (done == 0)
            {
                screen.extended = true;
                screen.layout = layout;
                screen.state = GPU_SCREEN_SHOWN;
                char *out = gpu_text(gpu_text(text, "Second screen on "), gpu_port_name(screen.port));
                out = gpu_number(gpu_text(out, layout == EXTEND_MONITOR + 1u ? ": the desktop moves onto it alone, "
                                                                            : ": the desktop extends onto it, "),
                                 own.source_width);
                out = gpu_number(gpu_text(out, "x"), own.source_height);
                out = gpu_text(out, layout == EXTEND_LEFT + 1u      ? " left of the panel; "
                                    : layout == EXTEND_RIGHT + 1u ? " right of the panel; "
                                                                  : " at its own size; ");
                gpu_text(gpu_number(out, screen.output.took_ms), " ms");
                log_line(text);
                if (layout == EXTEND_MONITOR + 1u && !debug_panel_on)
                {
                    panel_off();
                    debug_step("the panel is off");
                }
                write_report();
                return;
            }
            gpu_output_disable(&ops, &screen.output);
            char *out = gpu_number(gpu_text(text, "Second screen: the desktop cannot extend (kernel error "),
                                   (uint32_t)-done);
            gpu_text(out, "); it mirrors the panel");
            log_line(text);
        }
    }
    if (!error)
        error = gpu_output_enable(&ops, &output, &screen.output);
    if (!error && app_api->driver_device(DRIVER_DEVICE_GPU_MIRROR, 1, 0, result) != 0)
    {
        gpu_output_disable(&ops, &screen.output);
        error = GPU_OUTPUT_BUSY;
    }
    char *out = gpu_text(gpu_text(text, "Second screen on "), gpu_port_name(screen.port));
    if (error)
    {
        screen.state = GPU_SCREEN_FAILED;
        screen.error = error;
        out = gpu_text(gpu_text(out, ": did not start, "), gpu_output_error(error));
        if (screen.parsed_ok)
        {
            out = gpu_number(gpu_text(out, " ("), screen.parsed.mode.width);
            out = gpu_number(gpu_text(out, "x"), screen.parsed.mode.height);
            out = gpu_number(gpu_text(out, " at "), screen.parsed.clock_khz / 1000u);
            out = gpu_number(gpu_text(out, " MHz, "), screen.output.took_ms);
            gpu_text(out, " ms)");
        }
        log_line(text);
        if (error >= GPU_OUTPUT_PIPE)
        {
            static const char *const names[8] = {"PIPEBCONF", "PIPEBSTAT",  "FDI_TXB_CTL", "FDI_RXB_CTL",
                                                 "FDI_RXB_IIR", "PCH_DPLL_B", "TRANSBCONF", "PIPEBFRMCOUNT"};
            out = gpu_text(text, "Second screen: at the failure");
            for (unsigned i = 0; i < 8; ++i)
                out = gpu_hex(gpu_text(gpu_text(gpu_text(out, i ? ", " : " "), names[i]), " 0x"), screen.output.seen[i], 8);
            log_line(text);
        }
        write_report();
        return;
    }
    screen.state = GPU_SCREEN_SHOWN;
    if (screen.port == GPU_PORT_LVDS)
        backlight_apply();
    const gpu_output_state_t *o = &screen.output;
    out = gpu_number(gpu_text(out, ": mirroring, "), screen.parsed.mode.width);
    out = gpu_number(gpu_text(out, "x"), screen.parsed.mode.height);
    uint32_t mhz = millihertz(&screen.parsed);
    out = gpu_number(gpu_text(out, " at "), mhz / 1000u);
    out = gpu_number(gpu_text(out, "."), mhz / 100u % 10u);
    out = gpu_number(gpu_text(out, " Hz; the desktop "), output.source_width);
    out = gpu_number(gpu_text(out, "x"), output.source_height);
    out = gpu_number(gpu_text(out, " scaled to "), o->window.width);
    out = gpu_number(gpu_text(out, "x"), o->window.height);
    out = gpu_number(gpu_text(out, " at "), o->window.x);
    out = gpu_number(gpu_text(out, ","), o->window.y);
    out = gpu_number(gpu_text(out, "; DPLL n "), o->dpll.n);
    out = gpu_number(gpu_text(out, " m1 "), o->dpll.m1);
    out = gpu_number(gpu_text(out, " m2 "), o->dpll.m2);
    out = gpu_number(gpu_text(out, " p1 "), o->dpll.p1);
    out = gpu_number(gpu_text(out, " p2 "), o->dpll.p2);
    out = gpu_number(gpu_text(out, " ("), o->dpll.dot_khz);
    out = gpu_number(gpu_text(out, " kHz), FDI "), o->fdi.lanes);
    out = gpu_text(out, o->fdi.lanes == 1 ? " lane" : " lanes");
    gpu_text(gpu_number(gpu_text(out, "; "), o->took_ms), " ms");
    log_line(text);
    if (screen.panel_second)
        monitor_power(screens_mode != GPU_SCREENS_LAPTOP);
    else if (screens_mode == GPU_SCREENS_EXTERNAL)
        panel_off();
    write_report();
}

/* Whether a monitor came, went or changed; then what it should show */
static void screens_look(void)
{
    uint32_t found = GPU_PORT_NONE;
    bool hotplug;
    if (screen.port && gpu_port_connected(&ops, screen.port, &hotplug))
        found = screen.port;
    for (unsigned i = 0; !found && i < sizeof(screen_ports) / sizeof(screen_ports[0]); ++i)
        if ((ports_present & 1u << screen_ports[i]) && gpu_port_connected(&ops, screen_ports[i], &hotplug))
            found = screen_ports[i];
    if (!found)
    {
        if (!screen.port || ++screen.misses < SCREENS_GONE_LOOKS)
            return;
        char text[80];
        gpu_text(gpu_text(gpu_text(text, "Second screen: the monitor on "), gpu_port_name(screen.port)), " is gone");
        screen_stop();
        log_line(text);
        screen.port = GPU_PORT_NONE;
        screen.state = GPU_SCREEN_NONE;
        screen.tried = false;
        write_report();
        return;
    }
    screen.misses = 0;
    /* the whole EDID for a new port, else every SCREENS_EDID_LOOKS looks (another monitor
       on the same port) */
    if (found == screen.port && ++screen.edid_looks < SCREENS_EDID_LOOKS && !(screen.output.on && reg_read(PIPEASRC) != screen.source))
        return;
    screen.edid_looks = 0;
    uint8_t edid[128];
    if (!gpu_gmbus_read(&ops, gpu_port_pin(found), 0, edid, 128))
        return;
    bool same = found == screen.port;
    for (unsigned i = 0; same && i < 128; ++i)
        same = edid[i] == screen.edid[i];
    if (!same)
    {
        if (screen.port)
            screen_stop();
        screen.port = found;
        for (unsigned i = 0; i < 128; ++i)
            screen.edid[i] = edid[i];
        screen.parsed_ok = gpu_edid_parse(edid, &screen.parsed);
        char text[200];
        if (screen.parsed_ok)
            gpu_edid_line(text, gpu_port_name(found), &screen.parsed);
        else
            gpu_text(gpu_text(text, gpu_port_name(found)), ": a monitor answers, its EDID is damaged");
        log_line(text);
        screen.tried = false;
    }
    /* a session ended (the kernel gave plane A its framebuffer back): the next one extends again */
    uint32_t state[4] = {0};
    if (screen.extended && app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 10, 0, state) == 0 && !state[0] &&
        app_api->driver_device(DRIVER_DEVICE_GPU_EXTEND, screen.layout,
                               screen.parsed.mode.width << 16 | screen.parsed.mode.height, result) == 0)
        log_line("Second screen: the new session's desktop extends onto it again");
    /* the desktop changed size: the mirror follows */
    if (screen.output.on && reg_read(PIPEASRC) != screen.source)
    {
        screen_stop();
        screen.tried = false;
    }
    if (!screen.tried)
        screen_start();
}

/* A new mode from Setup */
static void screens_set(uint32_t mode)
{
    if (mode >= GPU_SCREENS_MODES || (mode == screens_mode && screens_written))
        return;
    screens_mode = mode;
    screens_written = true;
    dirty = true;
    dirty_at = app_api->milliseconds();
    if (!screen.port)
        return;
    if (screen.panel_second)
    {
        /* the panel on pipe B: EXTERNAL turns it off; LAPTOP turns the monitor off */
        if (mode == GPU_SCREENS_EXTERNAL)
        {
            monitor_power(true);
            screen_stop();
            screen.state = GPU_SCREEN_IDLE;
            log_line("Second screen: the laptop's panel is off (only the monitor)");
        }
        else if (screen.output.on)
            monitor_power(mode != GPU_SCREENS_LAPTOP);
        else
            screen_start();
        write_report();
        return;
    }
    if (mode == GPU_SCREENS_LAPTOP)
    {
        screen_stop();
        screen.state = GPU_SCREEN_IDLE;
        log_line("Second screen: not used (only the panel)");
    }
    else if (screen.output.on && (own_layout(mode) || screen.extended))
    {
        /* pipe B runs in another size for the desktop in the monitor's own size than for a mirror */
        screen_stop();
        screen_start();
    }
    else if (screen.output.on)
    {
        if (mode == GPU_SCREENS_MIRROR)
            panel_on();
        else
            panel_off();
    }
    else
        screen_start();
    write_report();
}

/* ------------------------------------------------------------------ power saving */

/* Every half second (every tenth of one while the screens are dark): how long the keyboard
   and mouse have rested (the kernel, igd_info page 9), the battery and the lid (SYS_POWER).
   Rest of SCREENOFF= minutes darkens the panel (its sequencer: backlight, then power) and
   turns off the port of each monitor; a key or the mouse brings them back. A closed lid
   darkens only the panel. On battery the backlight is dimmed to GPU_DIM_PERCENT of the level. */
#define POWER_TICK_MS 500u
#define POWER_DARK_TICK_MS 100u
static struct
{
    uint32_t tick_at;
    bool on_battery, lid_known, lid_closed;
    bool dark;      /* the monitors' ports are off for rest */
    bool panel_off; /* the panel is off for rest or the lid */
    uint32_t ports[2], values[2];
    unsigned port_count;
    uint32_t rc6_state; /* igd_info page 9 */
    bool rc6_told;
} power;

static uint32_t shown_level(void)
{
    return dim && power.on_battery ? gpu_dimmed_level(level, GPU_DIM_PERCENT) : level;
}

static void backlight_apply(void)
{
    if (backlight_ok)
        (void)gpu_backlight_set(&ops, shown_level());
}

/* The ports of the monitors that show the desktop now */
static void dark_ports(void)
{
    power.port_count = 0;
    if (screen.output.on && screen.port != GPU_PORT_LVDS)
        power.ports[power.port_count++] = gpu_port_register(screen.port);
    if (screen.panel_second && !screen.monitor_off)
        power.ports[power.port_count++] = gpu_port_register(screen.monitor_port);
}

static uint32_t port_enable_bit(uint32_t reg)
{
    return reg == PCH_ADPA ? ADPA_DAC_ENABLE : HDMI_ENABLE;
}

static void power_tick(void)
{
    char text[160];
    uint32_t page[4] = {0, 0, 0, 0};
    uint32_t idle = app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 9, 0, page) == 0 ? page[0] : 0u;
    power.rc6_state = page[1] & 0xFFu;
    if (rc6 && !power.rc6_told && page[3] >= 20u)
    {
        /* ten seconds after RC6 went on: how often the engine slept */
        power.rc6_told = true;
        gpu_text(gpu_number(gpu_text(gpu_number(gpu_text(text, "Power: RC6 found the render engine asleep in "),
                                                page[2]), " of "),
                            page[3]),
                 " looks (every half second)");
        log_line(text);
    }
    power_status_t status;
    if (app_api->version >= 17 && app_api->power(POWER_STATUS, (uintptr_t)&status) == 0)
    {
        bool battery = (status.flags & POWER_BATTERY) &&
                       ((status.flags & POWER_AC_KNOWN) ? !(status.flags & POWER_AC_ONLINE)
                                                        : (status.flags & POWER_DISCHARGING) != 0);
        if (battery != power.on_battery)
        {
            power.on_battery = battery;
            backlight_apply();
            if (backlight_ok && dim)
            {
                gpu_text(gpu_number(gpu_text(text, battery ? "Power: on battery, the backlight is dimmed to "
                                                           : "Power: on the adapter, the backlight is back at "),
                                    shown_level()),
                         "%");
                log_line(text);
            }
        }
        power.lid_known = (status.flags & POWER_LID) != 0;
        power.lid_closed = (status.flags & POWER_LID_CLOSED) != 0;
    }
    bool rested = gpu_rested(screen_off, idle);
    bool lid_dark = lid_action == GPU_LID_SCREEN_OFF && power.lid_known && power.lid_closed;
    /* the monitors */
    if (rested && !power.dark)
    {
        dark_ports();
        for (unsigned i = 0; i < power.port_count; ++i)
        {
            power.values[i] = reg_read(power.ports[i]);
            uint32_t off = power.values[i] & ~port_enable_bit(power.ports[i]);
            reg_write(power.ports[i], off);
            reg_write(power.ports[i], off);
        }
        power.dark = true;
        gpu_text(gpu_number(gpu_text(text, "Power: the screens are off after "), screen_off),
                 screen_off == 1 ? " minute without a key or the mouse" : " minutes without a key or the mouse");
        log_line(text);
    }
    else if (!rested && power.dark)
    {
        /* only ports that still show the desktop come back (a monitor may have gone meanwhile) */
        uint32_t saved[2] = {power.ports[0], power.ports[1]}, values[2] = {power.values[0], power.values[1]};
        unsigned count = power.port_count;
        dark_ports();
        for (unsigned i = 0; i < count; ++i)
            for (unsigned j = 0; j < power.port_count; ++j)
                if (saved[i] == power.ports[j])
                {
                    reg_write(saved[i], values[i]);
                    reg_write(saved[i], values[i]);
                }
        power.dark = false;
        log_line("Power: the screens are on again");
    }
    /* the panel: for rest or the closed lid, unless the second screen turned it off already */
    bool panel_dark = rested || lid_dark;
    if (panel_dark && gpu_panel_powered(&ops))
    {
        /* also when something lit it meanwhile (the second screen's settings) */
        bool first = !power.panel_off;
        (void)gpu_panel_power(&ops, false);
        power.panel_off = true;
        if (first && lid_dark && !rested)
            log_line(screen.state == GPU_SCREEN_SHOWN && !screen.panel_second
                         ? "Power: the lid is closed: the panel is off, the monitor keeps the desktop"
                         : "Power: the lid is closed: the panel is off");
    }
    else if (!panel_dark && power.panel_off)
    {
        power.panel_off = false;
        bool wanted = !screen.panel_off && !(screen.panel_second && !screen.output.on);
        if (wanted)
        {
            (void)gpu_panel_power(&ops, true);
            backlight_apply();
        }
        if (power.lid_known && !power.lid_closed && !power.dark)
            log_line("Power: the panel is on again");
    }
}

static void answer_power(uint32_t sender)
{
    gpu_power_msg_t reply = {.type = GPU_MSG_POWER, .screen_off = screen_off, .dim = dim, .lid = lid_action, .rc6 = rc6};
    reply.state = (power.dark ? GPU_POWER_DARK : 0u) | (power.on_battery ? GPU_POWER_BATTERY : 0u) |
                  (power.on_battery && dim && backlight_ok ? GPU_POWER_DIMMED : 0u) |
                  (power.lid_known ? GPU_POWER_LID : 0u) | (power.lid_closed ? GPU_POWER_LID_CLOSED : 0u) |
                  (power.rc6_state == 1u ? GPU_POWER_RC6_ON : 0u) | (power.rc6_state == 2u ? GPU_POWER_RC6_FAILED : 0u);
    reply.recover = recover;
    if (app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 11, 0, result) == 0)
    {
        reply.state |= (result[0] & 1u ? GPU_POWER_RECOVERING : 0u) | (result[0] & 4u ? GPU_POWER_GAVE_UP : 0u);
        reply.hangs = result[1];
        reply.recovered = result[3];
    }
    (void)app_api->msg_send(sender, &reply, sizeof(reply));
}

static void power_set(const gpu_power_msg_t *asked)
{
    static const uint8_t minutes[] = {0, 1, 2, 5, 10, 15, 30};
    bool known = false;
    for (unsigned i = 0; i < sizeof(minutes); ++i)
        known = known || asked->screen_off == minutes[i];
    if (known && asked->screen_off != screen_off)
    {
        screen_off = asked->screen_off;
        screen_off_written = true;
    }
    if ((asked->dim != 0) != dim)
    {
        dim = asked->dim != 0;
        dim_written = true;
        backlight_apply();
    }
    if (asked->lid < GPU_LID_ACTIONS && asked->lid != lid_action)
    {
        lid_action = asked->lid;
        lid_written = true;
    }
    if ((asked->rc6 != 0) != rc6)
    {
        rc6 = asked->rc6 != 0;
        rc6_written = true;
        power.rc6_told = false;
        (void)app_api->driver_device(DRIVER_DEVICE_GPU_CLOCK, clock_mode, rc6 ? 1u : 0u, result);
        log_line(rc6 ? "Power: RC6 on (RC6=ON in /SYSTEM/GPU.CFG)" : "Power: RC6 off");
    }
    if ((asked->recover != 0) != recover)
    {
        recover = asked->recover != 0;
        recover_written = true;
        /* at once: a live USB stick forgets GPU.CFG at the next start */
        (void)app_api->driver_device(DRIVER_DEVICE_GPU_RECOVER, recover ? 1u : 0u, 0, result);
        log_line(recover ? "Recovery: on (RECOVER=ON in /SYSTEM/GPU.CFG)" : "Recovery: off");
    }
    dirty = true;
    dirty_at = app_api->milliseconds();
}

static void answer_screens(uint32_t sender)
{
    gpu_screens_msg_t reply = {.type = GPU_MSG_SCREENS,
                               .mode = screens_mode,
                               .state = screen.port ? screen.state : GPU_SCREEN_NONE,
                               .error = screen.error,
                               .port = screen.port,
                               .panel_off = screen.panel_off,
                               .own_size = screen.extended};
    if (screen.port && screen.parsed_ok)
    {
        reply.width = screen.parsed.mode.width;
        reply.height = screen.parsed.mode.height;
        reply.millihertz = millihertz(&screen.parsed);
        const char *name = screen.parsed.name[0] ? screen.parsed.name : screen.parsed.maker;
        for (unsigned i = 0; i + 1 < sizeof(reply.name) && name[i]; ++i)
            reply.name[i] = name[i];
    }
    (void)app_api->msg_send(sender, &reply, sizeof(reply));
}

static void answer(uint32_t sender)
{
    gpu_backlight_msg_t reply = {.type = GPU_MSG_BACKLIGHT, .percent = shown_level(), .available = backlight_ok};
    (void)app_api->msg_send(sender, &reply, sizeof(reply));
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 0, 0, result) != 0)
    {
        app_api->print("GPU: no Intel HD Graphics of the Ironlake generation; the firmware's framebuffer stays.\n");
        return 1;
    }
    load_settings();
    survey();
    if (backlight_ok)
        (void)gpu_backlight_set(&ops, level);
    if (modeset)
    {
        uint32_t monitor = gpu_port_on_pipe_a(&ops);
        if (detect && monitor && panel_parsed_ok && !(reg_read(PCH_LVDS) & LVDS_PORT_EN))
            (void)panel_back_to_a(monitor);
        native_mode();
    }
    else
        log_line("Native mode: off (MODESET=OFF in /SYSTEM/GPU.CFG)");
    /* how the GPU's clock starts, before the kernel tests the GPU with the desktop */
    (void)app_api->driver_device(DRIVER_DEVICE_GPU_CLOCK, clock_mode, rc6 ? 1u : 0u, result);
    clock_at = app_api->milliseconds();
    if (rc6)
        log_line("Power: RC6 asked for (RC6=ON in /SYSTEM/GPU.CFG); the kernel starts it with the acceleration");
    if (recover)
        log_line("Recovery: on (RECOVER=ON in /SYSTEM/GPU.CFG): after a hang the kernel resets the render engine");
    /* after the mode: the kernel takes the framebuffer as it is now */
    uint32_t allow = accel ? (render3d ? (draw_all ? 15u : 7u) : 3u) : 1u;
    if (flip && app_api->driver_device(DRIVER_DEVICE_GPU_FLIP, allow | (blur ? 0u : 16u) | (lens ? 0u : 32u) | (recover ? 64u : 0u),
                                       0, result) == 0)
    {
        log_line("Page flipping: allowed; the kernel starts it with the desktop (see /SYSTEM/LOG.TXT)");
        log_line(accel ? "2D acceleration: allowed; the kernel tests the render engine when the desktop opens"
                       : "2D acceleration: off (ACCEL=OFF in /SYSTEM/GPU.CFG)");
    }
    else
        log_line(flip ? "Page flipping: the kernel refused it" : "Page flipping: off (FLIP=OFF in /SYSTEM/GPU.CFG)");
    accel_told = !flip || !accel;
    /* the second screen needs the panel on pipe A (the firmware's or the native mode) */
    gpu_pipe_t panel;
    gpu_pipe_mode(&ops, 0, &panel);
    screens_on = detect && panel.active && panel.plane;
    uint32_t monitor = screens_on ? gpu_port_on_pipe_a(&ops) : GPU_PORT_NONE;
    if (monitor && !(reg_read(PCH_LVDS) & LVDS_PORT_EN))
    {
        /* the firmware shows the desktop on a monitor and left the panel dark: the panel
           becomes the second screen (no looking for other monitors meanwhile) */
        screens_on = false;
        char text[200];
        char *out = gpu_text(gpu_text(text, "Second screen: the firmware shows the desktop on "), gpu_port_name(monitor));
        gpu_text(out, panel_parsed_ok ? " (pipe A); the laptop's panel gets pipe B"
                                      : " (pipe A); the laptop's panel gives no EDID, it stays dark");
        log_line(text);
        if (panel_parsed_ok)
        {
            screen.panel_second = true;
            screen.monitor_port = monitor;
            screen.monitor_value = reg_read(gpu_port_register(monitor));
            screen.port = GPU_PORT_LVDS;
            screen.parsed = panel_parsed;
            screen.parsed_ok = true;
            for (unsigned i = 0; i < 128; ++i)
                screen.edid[i] = panel_edid[i];
            screen_start();
        }
    }
    else if (screens_on)
    {
        ports_present = gpu_ports_present(&ops);
        char text[160];
        char *out = gpu_text(text, "Second screen: looks for a monitor on");
        for (unsigned i = 0; i < sizeof(screen_ports) / sizeof(screen_ports[0]); ++i)
            if (ports_present & 1u << screen_ports[i])
            {
                bool hotplug = false;
                (void)gpu_port_connected(&ops, screen_ports[i], &hotplug);
                out = gpu_text(gpu_text(out, " "), gpu_port_name(screen_ports[i]));
                out = gpu_text(out, hotplug ? " (hotplug)," : " (GMBUS),");
            }
        out[-1] = '\0';
        gpu_text(out - 1, " every 3 s");
        log_line(text);
        screens_look();
        screen.look_at = app_api->milliseconds();
    }
    else
        log_line(!detect ? "Second screen: off (DETECT=OFF in /SYSTEM/GPU.CFG)"
                         : "Second screen: off, pipe A does not show the desktop");
    (void)app_api->write_file(REPORT_PATH, (const uint8_t *)report, (uint32_t)(report_end - report));
    for (;;)
    {
        static uint8_t message[MSG_SIZE_LIMIT];
        uint32_t sender = 0;
        uint32_t wait = dirty ? SAVE_DELAY_MS : !accel_told ? ACCEL_LOOK_MS : MSG_WAIT;
        if (accel && clock_mode != 2u && wait > CLOCK_TICK_MS)
            wait = CLOCK_TICK_MS; /* the tick that slows an idle GPU */
        if (screens_on && wait > SCREENS_LOOK_MS)
            wait = SCREENS_LOOK_MS;
        uint32_t power_every = power.dark || power.panel_off ? POWER_DARK_TICK_MS : POWER_TICK_MS;
        if (wait > power_every)
            wait = power_every;
        int32_t size = app_api->msg_receive(message, sizeof(message), &sender, wait);
        if (!accel_told)
            tell_accel();
        if (accel && clock_mode != 2u && app_api->milliseconds() - clock_at >= CLOCK_TICK_MS)
        {
            (void)app_api->driver_device(DRIVER_DEVICE_GPU_CLOCK, clock_mode, rc6 ? 1u : 0u, result);
            clock_at = app_api->milliseconds();
        }
        if (size >= 8 && sender && (((const uint32_t *)message)[0] == GPU_MSG_POWER_GET ||
                                    ((const uint32_t *)message)[0] == GPU_MSG_POWER_SET))
        {
            if (((const uint32_t *)message)[0] == GPU_MSG_POWER_SET && size >= (int32_t)sizeof(gpu_power_msg_t))
                power_set((const gpu_power_msg_t *)message);
            answer_power(sender);
        }
        else if (size >= 4 && sender && (((const uint32_t *)message)[0] == GPU_MSG_RECOVERY_GET ||
                                         ((const uint32_t *)message)[0] == GPU_MSG_HANG_TEST))
        {
            gpu_recovery_msg_t answer = {.type = GPU_MSG_RECOVERY};
            if (((const uint32_t *)message)[0] == GPU_MSG_HANG_TEST)
            {
                answer.result = recover ? app_api->driver_device(DRIVER_DEVICE_GPU_HANG_TEST, 0, 0, result) : PROCESS_DENIED;
                log_line(answer.result == 0 ? "Recovery: the hang test hung the render engine (see /SYSTEM/LOG.TXT)"
                                            : "Recovery: the hang test was refused (RECOVER=ON, the GPU at work?)");
            }
            if (app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 11, 0, result) == 0)
            {
                answer.state = result[0];
                answer.hangs = result[1];
                answer.attempts = result[2];
                answer.back = result[3];
            }
            if (app_api->driver_device(DRIVER_DEVICE_GPU_INFO, 2, 0, result) == 0)
                answer.accel_state = result[0];
            (void)app_api->msg_send(sender, &answer, sizeof(answer));
        }
        else if (size >= 8 && sender && (((const uint32_t *)message)[0] == GPU_MSG_SCREENS_GET ||
                                    ((const uint32_t *)message)[0] == GPU_MSG_SCREENS_SET))
        {
            if (((const uint32_t *)message)[0] == GPU_MSG_SCREENS_SET)
                screens_set(((const uint32_t *)message)[1]);
            answer_screens(sender);
        }
        else if (size >= (int32_t)sizeof(gpu_backlight_msg_t) && sender)
        {
            const gpu_backlight_msg_t *asked = (const gpu_backlight_msg_t *)message;
            if (asked->type == GPU_MSG_BACKLIGHT_SET && backlight_ok)
            {
                /* the slider shows what the panel shows: dimmed on battery, the level is higher */
                uint32_t percent = asked->percent;
                if (dim && power.on_battery)
                    percent = gpu_undimmed_level(percent, GPU_DIM_PERCENT);
                level = percent < BACKLIGHT_LEAST ? BACKLIGHT_LEAST : percent > 100u ? 100u : percent;
                backlight_apply();
                dirty = true;
                dirty_at = app_api->milliseconds();
            }
            if (asked->type == GPU_MSG_BACKLIGHT_SET || asked->type == GPU_MSG_BACKLIGHT_GET)
                answer(sender);
        }
        if (screens_on && app_api->milliseconds() - screen.look_at >= SCREENS_LOOK_MS)
        {
            uint32_t began = app_api->milliseconds();
            screens_look();
            screen.look_at = app_api->milliseconds();
            /* a look takes a few ms; a long one goes into the log (the first few times) */
            static uint32_t long_looks;
            if (screen.look_at - began >= SCREENS_LONG_LOOK_MS && long_looks < 5u)
            {
                ++long_looks;
                char text[96];
                gpu_text(gpu_number(gpu_text(text, "Second screen: looking for a monitor took "), screen.look_at - began),
                         " ms");
                log_line(text);
            }
        }
        if (app_api->milliseconds() - power.tick_at >= (power.dark || power.panel_off ? POWER_DARK_TICK_MS : POWER_TICK_MS))
        {
            power_tick();
            power.tick_at = app_api->milliseconds();
        }
        if (dirty && app_api->milliseconds() - dirty_at >= SAVE_DELAY_MS)
            save_settings();
    }
}
