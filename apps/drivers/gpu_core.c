#include "gpu.h"

/* GPU.DRV: Intel HD Graphics of the Ironlake generation (Pentium P6000 and the Core i3/i5 of
   2010), ROLE=DISPLAY with PCI=8086:0046 (laptops) or 8086:0042 (desktops) in DRIVERS.CFG.
   The system keeps drawing on the framebuffer the firmware set up (GOP or VESA); this driver
   adds what that cannot do:
     - a report in /SYSTEM/GPU.TXT: the chip, the registers of the pipes, planes, panel
       fitters, ports, PLLs, panel power and backlight, and the EDID of each display it finds
       over GMBUS (hex and read out: maker, model, size, preferred mode);
     - the backlight of the panel (BLC_PWM): programs ask for a level with gpu_api.h messages
       (quick settings has a slider), kept in /SYSTEM/GPU.CFG as LEVEL=;
     - unless MODESET=OFF in /SYSTEM/GPU.CFG, the panel's native resolution when the firmware
       scaled a smaller mode onto it (the panel fitter): the plane gets the native size and the
       desktop the new framebuffer; when the pipe does not run afterwards the old registers come
       back;
     - unless FLIP=OFF, page flipping with three buffers, which the kernel does (igd.c, flip.c).
   Every step writes lines to the system log, so a report from a computer without Linux tells
   what the chip said. */

/* ------------------------------------------------------------------ registers */

/* Named registers for the report */
static const gpu_named_t named[] = {
    {"HTOTAL_A", 0x60000u}, {"HBLANK_A", 0x60004u}, {"HSYNC_A", 0x60008u}, {"VTOTAL_A", 0x6000Cu},
    {"VBLANK_A", 0x60010u}, {"VSYNC_A", 0x60014u}, {"PIPEASRC", 0x6001Cu}, {"FDI_TXA_CTL", 0x60100u},
    {"HTOTAL_B", 0x61000u}, {"HBLANK_B", 0x61004u}, {"HSYNC_B", 0x61008u}, {"VTOTAL_B", 0x6100Cu},
    {"VBLANK_B", 0x61010u}, {"VSYNC_B", 0x61014u}, {"PIPEBSRC", 0x6101Cu}, {"FDI_TXB_CTL", 0x61100u},
    {"PFA_WIN_POS", 0x68070u}, {"PFA_WIN_SZ", 0x68074u}, {"PFA_CTL_1", 0x68080u},
    {"PFB_WIN_POS", 0x68870u}, {"PFB_WIN_SZ", 0x68874u}, {"PFB_CTL_1", 0x68880u},
    {"PIPEACONF", 0x70008u}, {"PIPEASTAT", 0x70024u}, {"PIPEAFRMCOUNT", 0x70040u},
    {"DSPACNTR", 0x70180u}, {"DSPALINOFF", 0x70184u}, {"DSPASTRIDE", 0x70188u}, {"DSPASURF", 0x7019Cu},
    {"DSPATILEOFF", 0x701A4u},
    {"PIPEBCONF", 0x71008u}, {"PIPEBSTAT", 0x71024u}, {"PIPEBFRMCOUNT", 0x71040u},
    {"DSPBCNTR", 0x71180u}, {"DSPBLINOFF", 0x71184u}, {"DSPBSTRIDE", 0x71188u}, {"DSPBSURF", 0x7119Cu},
    {"BLC_PWM_CPU_CTL2", 0x48250u}, {"BLC_PWM_CPU_CTL", 0x48254u},
    {"BLC_PWM_PCH_CTL1", 0xC8250u}, {"BLC_PWM_PCH_CTL2", 0xC8254u},
    {"PCH_DPLL_A", 0xC6014u}, {"PCH_DPLL_B", 0xC6018u}, {"PCH_FPA0", 0xC6040u}, {"PCH_FPA1", 0xC6044u},
    {"PCH_FPB0", 0xC6048u}, {"PCH_FPB1", 0xC604Cu}, {"PCH_DPLL_SEL", 0xC7000u},
    {"PCH_PP_STATUS", 0xC7200u}, {"PCH_PP_CONTROL", 0xC7204u}, {"PCH_PP_ON_DELAYS", 0xC7208u},
    {"PCH_PP_OFF_DELAYS", 0xC720Cu}, {"PCH_PP_DIVISOR", 0xC7210u},
    {"TRANS_HTOTAL_A", 0xE0000u}, {"TRANS_VTOTAL_A", 0xE000Cu}, {"TRANS_HTOTAL_B", 0xE1000u},
    {"TRANS_VTOTAL_B", 0xE100Cu},
    {"PCH_ADPA", 0xE1100u}, {"PCH_HDMIB", 0xE1140u}, {"PCH_HDMIC", 0xE1150u}, {"PCH_HDMID", 0xE1160u},
    {"PCH_LVDS", 0xE1180u},
    {"TRANSACONF", 0xF0008u}, {"FDI_RXA_CTL", 0xF000Cu}, {"TRANSBCONF", 0xF1008u}, {"FDI_RXB_CTL", 0xF100Cu},
    {"FDI_RXB_IIR", 0xF1014u}, {"PIPEB_DATA_M1", 0x61030u}, {"PIPEB_DATA_N1", 0x61034u},
    {"PIPEB_LINK_M1", 0x61040u}, {"PIPEB_LINK_N1", 0x61044u}, {"PIPEA_DATA_M1", 0x60030u},
    {"PIPEA_DATA_N1", 0x60034u}, {"FDI_PLL_BIOS_0", 0x46000u}, {"PCH_DREF_CONTROL", 0xC6200u},
    {"WM0_PIPEA", 0x45100u}, {"WM0_PIPEB", 0x45104u}, {"WM1_LP", 0x45108u}, {"WM2_LP", 0x4510Cu},
    {"WM3_LP", 0x45110u}, {"SDEISR", 0xC4000u}, {"PCH_PORT_HOTPLUG", 0xC4030u},
};

const gpu_named_t *gpu_named(unsigned *count)
{
    *count = sizeof(named) / sizeof(named[0]);
    return named;
}

/* ------------------------------------------------------------------ GMBUS and EDID */

/* Pins of the PCH's GMBUS: the buses where displays answer at 0x50 */
static const gpu_pin_t pins[] = {
    {3, "LVDS panel"}, {2, "VGA"}, {5, "HDMI/DP B"}, {4, "HDMI/DP C"}, {6, "HDMI/DP D"},
};

const gpu_pin_t *gpu_pins(unsigned *count)
{
    *count = sizeof(pins) / sizeof(pins[0]);
    return pins;
}

/* Waits for one of the bits of GMBUS2; false on a NAK or after the time is up */
static bool gmbus_wait(const gpu_ops_t *ops, uint32_t bits)
{
    for (uint32_t i = 0; i < GMBUS_POLLS; ++i)
    {
        uint32_t status = ops->read(GMBUS2);
        if (status & GMBUS_SATOER)
            return false;
        if (status & bits)
            return true;
        ops->pause();
    }
    return false;
}

static void gmbus_reset(const gpu_ops_t *ops)
{
    ops->write(GMBUS1, GMBUS_SW_CLR_INT);
    ops->write(GMBUS1, 0);
    ops->write(GMBUS0, 0);
}

static bool gmbus_read_once(const gpu_ops_t *ops, uint32_t pin, uint32_t offset, uint8_t *data, uint32_t count)
{
    gmbus_reset(ops);
    ops->write(GMBUS0, GMBUS_RATE_100K | pin);
    ops->write(GMBUS1, GMBUS_SW_RDY | GMBUS_CYCLE_INDEX | GMBUS_CYCLE_WAIT | count << GMBUS_BYTE_COUNT_SHIFT |
                           (offset & 0xFFu) << GMBUS_SLAVE_INDEX_SHIFT | EDID_ADDRESS << 1 | GMBUS_READ);
    for (uint32_t done = 0; done < count;)
    {
        if (!gmbus_wait(ops, GMBUS_HW_RDY))
        {
            gmbus_reset(ops);
            return false;
        }
        uint32_t value = ops->read(GMBUS3);
        for (uint32_t b = 0; b < 4 && done < count; ++b, ++done)
            data[done] = (uint8_t)(value >> (8 * b));
    }
    bool ended = gmbus_wait(ops, GMBUS_HW_WAIT_PHASE);
    ops->write(GMBUS1, GMBUS_SW_RDY | GMBUS_CYCLE_STOP);
    for (uint32_t i = 0; i < GMBUS_POLLS && (ops->read(GMBUS2) & GMBUS_ACTIVE); ++i)
        ops->pause();
    ops->write(GMBUS0, 0);
    return ended;
}

/* Reads count bytes (up to 256) from offset of the device at address 0x50 on pin, trying again
   after a miss as DRM does */
bool gpu_gmbus_read(const gpu_ops_t *ops, uint32_t pin, uint32_t offset, uint8_t *data, uint32_t count)
{
    for (uint32_t attempt = 0; attempt < GMBUS_TRIES; ++attempt)
    {
        if (gmbus_read_once(ops, pin, offset, data, count))
            return true;
        for (uint32_t i = 0; i < 10; ++i)
            ops->pause();
    }
    return false;
}

/* One quick look whether a display answers on pin (the first 8 bytes, no second try): the
   driver asks every few seconds whether a monitor came or went */
bool gpu_gmbus_probe(const gpu_ops_t *ops, uint32_t pin)
{
    uint8_t header[8];
    return gmbus_read_once(ops, pin, 0, header, sizeof(header)) && header[0] == 0x00 && header[1] == 0xFF;
}

bool gpu_edid_valid(const uint8_t edid[128])
{
    static const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    uint8_t sum = 0;
    for (unsigned i = 0; i < 128; ++i)
        sum = (uint8_t)(sum + edid[i]);
    for (unsigned i = 0; i < 8; ++i)
        if (edid[i] != header[i])
            return false;
    return sum == 0;
}

/* The block's maker, model, size and first detailed timing (its preferred mode) */
bool gpu_edid_parse(const uint8_t edid[128], gpu_edid_t *out)
{
    *out = (gpu_edid_t){0};
    if (!gpu_edid_valid(edid))
        return false;
    uint16_t maker = (uint16_t)(edid[8] << 8 | edid[9]);
    out->maker[0] = (char)('A' - 1 + ((maker >> 10) & 31));
    out->maker[1] = (char)('A' - 1 + ((maker >> 5) & 31));
    out->maker[2] = (char)('A' - 1 + (maker & 31));
    out->product = (uint16_t)(edid[10] | edid[11] << 8);
    out->year = 1990u + edid[17];
    out->width_cm = edid[21];
    out->height_cm = edid[22];
    out->digital = (edid[20] & 0x80u) != 0;
    out->extensions = edid[126];
    for (unsigned d = 0; d < 4; ++d)
    {
        const uint8_t *block = edid + 54 + 18 * d;
        if (block[0] || block[1])
        {
            if (out->clock_khz)
                continue;
            gpu_mode_t *m = &out->mode;
            out->clock_khz = (uint32_t)(block[0] | block[1] << 8) * 10u;
            m->width = (uint32_t)(block[2] | (block[4] & 0xF0u) << 4);
            m->hblank = (uint32_t)(block[3] | (block[4] & 0x0Fu) << 8);
            m->height = (uint32_t)(block[5] | (block[7] & 0xF0u) << 4);
            m->vblank = (uint32_t)(block[6] | (block[7] & 0x0Fu) << 8);
            m->hsync_offset = (uint32_t)(block[8] | (block[11] & 0xC0u) << 2);
            m->hsync_width = (uint32_t)(block[9] | (block[11] & 0x30u) << 4);
            m->vsync_offset = (uint32_t)((block[10] >> 4) | (block[11] & 0x0Cu) << 2);
            m->vsync_width = (uint32_t)((block[10] & 0x0Fu) | (block[11] & 0x03u) << 4);
            m->flags = block[17];
        }
        else if (block[3] == 0xFC)
        {
            /* the monitor's name: up to 13 characters, ended by a line feed */
            unsigned n = 0;
            for (; n < 13 && block[5 + n] != 0x0A; ++n)
                out->name[n] = (char)(block[5 + n] >= 32 && block[5 + n] < 127 ? block[5 + n] : '?');
            out->name[n] = '\0';
        }
    }
    return out->clock_khz != 0;
}

/* ------------------------------------------------------------------ the pipe and the panel */

/* The mode a pipe runs: its active size and totals from the timing registers (each holds the
   value minus one in its low and high halves) */
void gpu_pipe_mode(const gpu_ops_t *ops, uint32_t pipe, gpu_pipe_t *out)
{
    uint32_t base = pipe ? 0x61000u : 0x60000u;
    uint32_t htotal = ops->read(base), vtotal = ops->read(base + 0x0Cu), source = ops->read(base + 0x1Cu);
    out->active = (ops->read(pipe ? PIPEBCONF : PIPEACONF) & PIPE_ENABLE) != 0;
    out->width = (htotal & 0xFFFu) + 1u;
    out->htotal = (htotal >> 16 & 0x1FFFu) + 1u;
    out->height = (vtotal & 0xFFFu) + 1u;
    out->vtotal = (vtotal >> 16 & 0x1FFFu) + 1u;
    out->source_width = (source >> 16 & 0xFFFu) + 1u;
    out->source_height = (source & 0xFFFu) + 1u;
    uint32_t fitter = ops->read(pipe ? PFB_CTL_1 : PFA_CTL_1);
    out->fitted = (fitter & PF_ENABLE) != 0;
    uint32_t control = ops->read(pipe ? DSPBCNTR : DSPACNTR);
    out->plane = (control & DISPLAY_PLANE_ENABLE) != 0;
    out->stride = ops->read(pipe ? DSPBSTRIDE : DSPASTRIDE);
    out->surface = ops->read(pipe ? DSPBSURF : DSPASURF);
}

/* ------------------------------------------------------------------ backlight */

/* The PWM's period (BLC_PWM_PCH_CTL2 bits 31:16) and the duty of the CPU's control */
bool gpu_backlight(const gpu_ops_t *ops, uint32_t *maximum, uint32_t *duty)
{
    *maximum = ops->read(BLC_PWM_PCH_CTL2) >> 16;
    *duty = ops->read(BLC_PWM_CPU_CTL) & 0xFFFFu;
    return *maximum != 0;
}

/* Sets a level of 0 to 100 percent; 5 percent at least, so the panel never goes dark */
uint32_t gpu_backlight_set(const gpu_ops_t *ops, uint32_t percent)
{
    uint32_t maximum, duty;
    if (!gpu_backlight(ops, &maximum, &duty))
        return 0;
    if (percent > 100u)
        percent = 100u;
    if (percent < BACKLIGHT_LEAST)
        percent = BACKLIGHT_LEAST;
    duty = (maximum * percent + 50u) / 100u;
    if (!duty)
        duty = 1;
    ops->write(BLC_PWM_CPU_CTL, (ops->read(BLC_PWM_CPU_CTL) & 0xFFFF0000u) | duty);
    return duty;
}

uint32_t gpu_backlight_percent(const gpu_ops_t *ops)
{
    uint32_t maximum, duty;
    if (!gpu_backlight(ops, &maximum, &duty))
        return 0;
    uint32_t percent = (duty * 100u + maximum / 2u) / maximum;
    return percent > 100u ? 100u : percent;
}

uint32_t gpu_dimmed_level(uint32_t level, uint32_t percent)
{
    uint32_t dimmed = (level * percent + 50u) / 100u;
    return dimmed < BACKLIGHT_LEAST ? BACKLIGHT_LEAST : dimmed > 100u ? 100u : dimmed;
}

uint32_t gpu_undimmed_level(uint32_t shown, uint32_t percent)
{
    uint32_t level = percent ? (shown * 100u + percent / 2u) / percent : shown;
    return level < BACKLIGHT_LEAST ? BACKLIGHT_LEAST : level > 100u ? 100u : level;
}

bool gpu_rested(uint32_t minutes, uint32_t idle_ms)
{
    return minutes && minutes <= 240u && idle_ms >= minutes * 60000u;
}

/* ------------------------------------------------------------------ native mode */

/* The plan for the panel's own size: the firmware drives the pipe at the panel's timings and
   lets the panel fitter scale a smaller source onto it. Without the fitter the source is the
   panel's size, and the plane shows a framebuffer of that size (32 bits, stride rounded to 64
   bytes) at the surface where the firmware's framebuffer starts. */
bool gpu_native_plan(const gpu_pipe_t *pipe, uint32_t aperture_mib, uint32_t surface_offset, gpu_plan_t *plan)
{
    *plan = (gpu_plan_t){0};
    if (!pipe->active || !pipe->plane || !pipe->fitted)
        return false;
    if (pipe->width < 640 || pipe->height < 480 || pipe->width > 4096 || pipe->height > 4096)
        return false;
    if (pipe->source_width == pipe->width && pipe->source_height == pipe->height)
        return false;
    plan->width = pipe->width;
    plan->height = pipe->height;
    plan->stride = (pipe->width * 4u + 63u) & ~63u;
    uint64_t end = (uint64_t)surface_offset + (uint64_t)plan->stride * plan->height;
    if (end > (uint64_t)aperture_mib * 1024u * 1024u)
        return false;
    plan->source = (pipe->width - 1u) << 16 | (pipe->height - 1u);
    return true;
}

/* Programs the plan on a pipe: the fitter off, the source and the plane's stride; the surface
   register is written last, which makes the plane take the new values at the next vblank. */
void gpu_native_apply(const gpu_ops_t *ops, uint32_t pipe, const gpu_plan_t *plan)
{
    ops->write(pipe ? PFB_CTL_1 : PFA_CTL_1, 0);
    ops->write(pipe ? PFB_WIN_SZ : PFA_WIN_SZ, 0);
    ops->write(pipe ? PIPEBSRC : PIPEASRC, plan->source);
    ops->write(pipe ? DSPBSTRIDE : DSPASTRIDE, plan->stride);
    ops->write(pipe ? DSPBLINOFF : DSPALINOFF, 0);
    ops->write(pipe ? DSPBTILEOFF : DSPATILEOFF, 0);
    ops->write(pipe ? DSPBSURF : DSPASURF, ops->read(pipe ? DSPBSURF : DSPASURF));
}

/* The registers gpu_native_apply changes, to put back */
static const uint32_t saved_a[] = {PFA_CTL_1, PFA_WIN_POS, PFA_WIN_SZ, PIPEASRC, DSPASTRIDE, DSPALINOFF, DSPATILEOFF, DSPASURF};
static const uint32_t saved_b[] = {PFB_CTL_1, PFB_WIN_POS, PFB_WIN_SZ, PIPEBSRC, DSPBSTRIDE, DSPBLINOFF, DSPBTILEOFF, DSPBSURF};

void gpu_native_save(const gpu_ops_t *ops, uint32_t pipe, uint32_t saved[GPU_SAVED])
{
    const uint32_t *regs = pipe ? saved_b : saved_a;
    for (unsigned i = 0; i < GPU_SAVED; ++i)
        saved[i] = ops->read(regs[i]);
}

void gpu_native_restore(const gpu_ops_t *ops, uint32_t pipe, const uint32_t saved[GPU_SAVED])
{
    const uint32_t *regs = pipe ? saved_b : saved_a;
    for (unsigned i = 0; i < GPU_SAVED; ++i)
        ops->write(regs[i], saved[i]);
}

/* True when the pipe's frame counter moves within the given pauses (the pipe runs) */
bool gpu_pipe_runs(const gpu_ops_t *ops, uint32_t pipe, uint32_t pauses)
{
    uint32_t reg = pipe ? PIPEBFRMCOUNT : PIPEAFRMCOUNT;
    uint32_t first = ops->read(reg);
    for (uint32_t i = 0; i < pauses; ++i)
    {
        ops->pause();
        if (ops->read(reg) != first)
            return true;
    }
    return false;
}

/* ------------------------------------------------------------------ text */

char *gpu_hex(char *out, uint32_t value, unsigned digits)
{
    for (unsigned i = digits; i-- > 0;)
        *out++ = "0123456789ABCDEF"[(value >> (4 * i)) & 15u];
    *out = '\0';
    return out;
}

char *gpu_number(char *out, uint32_t value)
{
    char digits[12];
    unsigned n = 0;
    do
        digits[n++] = (char)('0' + value % 10u);
    while ((value /= 10u) != 0);
    while (n)
        *out++ = digits[--n];
    *out = '\0';
    return out;
}

char *gpu_text(char *out, const char *text)
{
    while (*text)
        *out++ = *text++;
    *out = '\0';
    return out;
}

/* One line about an EDID: "LVDS panel: LGD 0x02D8 "name" 2009, 31x17 cm, 1366x768 at 69.3 MHz" */
char *gpu_edid_line(char *out, const char *bus, const gpu_edid_t *edid)
{
    out = gpu_text(gpu_text(out, bus), ": ");
    out = gpu_text(out, edid->maker);
    out = gpu_hex(gpu_text(out, " 0x"), edid->product, 4);
    if (edid->name[0])
        out = gpu_text(gpu_text(gpu_text(out, " \""), edid->name), "\"");
    out = gpu_number(gpu_text(out, " "), edid->year);
    out = gpu_number(gpu_text(out, ", "), edid->width_cm);
    out = gpu_text(gpu_number(gpu_text(out, "x"), edid->height_cm), " cm, ");
    out = gpu_number(out, edid->mode.width);
    out = gpu_number(gpu_text(out, "x"), edid->mode.height);
    out = gpu_number(gpu_text(out, " at "), edid->clock_khz / 1000u);
    out = gpu_number(gpu_text(out, "."), edid->clock_khz / 100u % 10u);
    return gpu_text(out, " MHz");
}
