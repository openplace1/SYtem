#include "gpu.h"

/* External displays of Ironlake (gpu.h). The CPU's pipe B sends the desktop over FDI link B to
   the PCH, whose transcoder B (clocked by PCH DPLL B) drives the VGA DAC or an HDMI port. The
   order of the steps and their waits follow Intel's Ironlake display programming (volume 3)
   as Linux's i915 driver does them: FDI's PLLs, the panel fitter and the pipe; then FDI's
   training, the DPLL, the transcoder and the port. Pipe B's plane stays off here: the kernel
   shows the desktop on it and keeps it on the buffer the panel shows (igd.c, igd_mirror). */

static const char *const errors[GPU_OUTPUT_ERRORS] = {
    "it works",
    "there is no such port",
    "the monitor's mode does not fit (interlaced, smaller than the desktop or too fast for the port)",
    "no DPLL dividers give its clock",
    "the FDI link cannot carry the mode",
    "pipe B, its transcoder or the port is in use",
    "pipe B did not start",
    "FDI training found no bit lock",
    "FDI training found no symbol lock",
    "PCH transcoder B did not start",
    "pipe B counts no frames",
    "the panel's power did not come on",
};

const char *gpu_output_error(uint32_t error)
{
    return error < GPU_OUTPUT_ERRORS ? errors[error] : "unknown";
}

const char *gpu_port_name(uint32_t port)
{
    static const char *const names[GPU_PORTS] = {"none", "VGA", "HDMI B", "HDMI C", "HDMI D", "the laptop's panel (LVDS)"};
    return port < GPU_PORTS ? names[port] : "none";
}

uint32_t gpu_port_pin(uint32_t port)
{
    static const uint8_t pins[GPU_PORTS] = {0, 2, 5, 4, 6, 3};
    return port < GPU_PORTS ? pins[port] : 0;
}

uint32_t gpu_port_register(uint32_t port)
{
    static const uint32_t regs[GPU_PORTS] = {0, PCH_ADPA, PCH_HDMIB, PCH_HDMIC, PCH_HDMID, PCH_LVDS};
    return port < GPU_PORTS ? regs[port] : 0;
}

static bool is_hdmi(uint32_t port)
{
    return port >= GPU_PORT_HDMIB && port <= GPU_PORT_HDMID;
}

uint32_t gpu_ports_present(const gpu_ops_t *ops)
{
    uint32_t ports = 1u << GPU_PORT_VGA;
    for (uint32_t port = GPU_PORT_HDMIB; port <= GPU_PORT_HDMID; ++port)
        if (ops->read(gpu_port_register(port)) & HDMI_DETECTED)
            ports |= 1u << port;
    return ports;
}

bool gpu_port_connected(const gpu_ops_t *ops, uint32_t port, bool *hotplug)
{
    *hotplug = false;
    if (is_hdmi(port))
    {
        uint32_t index = port - GPU_PORT_HDMIB; /* B 0, C 1, D 2 */
        if (ops->read(PCH_PORT_HOTPLUG) & (1u << (4u + 8u * index)))
        {
            *hotplug = true;
            return (ops->read(SDEISR) & (1u << (8u + index))) != 0;
        }
    }
    return gpu_gmbus_probe(ops, gpu_port_pin(port));
}

uint32_t gpu_port_on_pipe_a(const gpu_ops_t *ops)
{
    for (uint32_t port = GPU_PORT_HDMIB; port <= GPU_PORT_HDMID; ++port)
    {
        uint32_t value = ops->read(gpu_port_register(port));
        if ((value & HDMI_ENABLE) && !(value & HDMI_PIPE_B))
            return port;
    }
    uint32_t adpa = ops->read(PCH_ADPA);
    return (adpa & ADPA_DAC_ENABLE) && !(adpa & ADPA_PIPE_B) ? GPU_PORT_VGA : GPU_PORT_NONE;
}

uint32_t gpu_lvds_channels(uint32_t lvds)
{
    if ((lvds & LVDS_B0B3_POWER) == LVDS_B0B3_POWER)
        return 2;
    return (lvds & LVDS_A0A2_POWER) == LVDS_A0A2_POWER ? 1u : 0u;
}

/* ------------------------------------------------------------------ the arithmetic */

/* The DPLL's dividers for a clock: Linux's limits for the DAC and HDMI of Ironlake (n 1-5,
   m1 12-22, m2 5-9 below m1, m 79-127, p1 1-8, p2 10 below 225 MHz and 5 above, VCO
   1.76-3.51 GHz) and its search: the smallest n, the largest m1, m2 and p1, within 0.585%. */
typedef struct
{
    uint32_t n_most, m_least, m_most, p_least, p_most, p1_least, p2;
} limits_t;

static bool find(uint32_t khz, const limits_t *limits, gpu_dpll_t *out)
{
    *out = (gpu_dpll_t){0};
    if (khz < 25000u || khz > GPU_DAC_MOST_KHZ)
        return false;
    uint32_t p2 = limits->p2;
    uint32_t most_error = (khz >> 8) + (khz >> 9);
    bool found = false;
    uint32_t max_n = limits->n_most;
    for (uint32_t n = 1; n <= max_n; ++n)
        for (uint32_t m1 = 22; m1 >= 12; --m1)
            for (uint32_t m2 = 9; m2 >= 5; --m2)
            {
                if (m1 <= m2)
                    continue;
                uint32_t m = 5u * (m1 + 2u) + m2 + 2u;
                if (m < limits->m_least || m > limits->m_most)
                    continue;
                uint32_t vco = (GPU_DPLL_REFCLK_KHZ * m + (n + 2u) / 2u) / (n + 2u);
                if (vco < 1760000u || vco > 3510000u)
                    continue;
                for (uint32_t p1 = 8; p1 >= limits->p1_least; --p1)
                {
                    uint32_t p = p1 * p2;
                    if (p < limits->p_least || p > limits->p_most)
                        continue;
                    uint32_t dot = (vco + p / 2u) / p;
                    if (dot < 25000u || dot > GPU_DAC_MOST_KHZ)
                        continue;
                    uint32_t error = dot > khz ? dot - khz : khz - dot;
                    if (error < most_error)
                    {
                        *out = (gpu_dpll_t){n, m1, m2, p1, p2, vco, dot};
                        most_error = error;
                        max_n = n;
                        found = true;
                    }
                }
            }
    return found;
}

bool gpu_dpll_find(uint32_t khz, gpu_dpll_t *out)
{
    const limits_t dac = {5, 79, 127, 5, 80, 1, khz < 225000u ? 10u : 5u};
    return find(khz, &dac, out);
}

bool gpu_dpll_find_lvds(uint32_t khz, uint32_t channels, gpu_dpll_t *out)
{
    static const limits_t single = {2, 79, 118, 28, 112, 2, 14}, dual = {3, 79, 127, 14, 56, 2, 7};
    if (!channels)
        channels = khz > GPU_LVDS_DUAL_KHZ ? 2u : 1u;
    return find(khz, channels == 2u ? &dual : &single, out);
}

/* FPB0: n, m1 and m2, with the charge pump tuned when m < 21 * n */
uint32_t gpu_dpll_fp(const gpu_dpll_t *dpll)
{
    uint32_t fp = dpll->n << 16 | dpll->m1 << 8 | dpll->m2;
    uint32_t m = 5u * (dpll->m1 + 2u) + dpll->m2 + 2u;
    if (m < 21u * dpll->n)
        fp |= FP_CB_TUNE;
    return fp;
}

/* PCH_DPLL_B: on, DAC/serial mode, p1 as a bit (for FPB0 and FPB1), p2, the non-spread
   reference (120 MHz), the high-speed clock for HDMI */
uint32_t gpu_dpll_control(const gpu_dpll_t *dpll, bool hdmi)
{
    uint32_t p1 = 1u << (dpll->p1 - 1u);
    uint32_t value = DPLL_VCO_ENABLE | DPLL_MODE_DAC_SERIAL | p1 << DPLL_P1_SHIFT | p1;
    if (dpll->p2 == 5u)
        value |= DPLL_P2_DIV_5;
    if (hdmi)
        value |= DPLL_SDVO_HIGH_SPEED;
    return value;
}

/* PCH_DPLL_B for a panel: LVDS mode, p1 as a bit, p2 14 or 7, the non-spread reference */
uint32_t gpu_dpll_control_lvds(const gpu_dpll_t *dpll)
{
    uint32_t p1 = 1u << (dpll->p1 - 1u);
    return DPLL_VCO_ENABLE | DPLL_MODE_LVDS | p1 << DPLL_P1_SHIFT | p1 | (dpll->p2 == 7u ? DPLL_LVDS_P2_7 : 0u);
}

/* m/n reduced to 24 bits, n a power of two (as Linux does for FDI) */
static void ratio(uint64_t m, uint64_t n, uint32_t *out_m, uint32_t *out_n)
{
    uint64_t pow = 1;
    while (pow < n && pow < 0x800000u)
        pow <<= 1;
    uint64_t scaled = n ? m * pow / n : 0;
    while (scaled > 0xFFFFFFu || pow > 0xFFFFFFu)
    {
        scaled >>= 1;
        pow >>= 1;
    }
    *out_m = (uint32_t)scaled;
    *out_n = (uint32_t)pow;
}

/* The FDI link: 2.7 GHz lanes (8 bits a symbol), up to 4 of them; a pixel needs bpp bits plus
   5% for the link's framing */
bool gpu_fdi_plan(uint32_t khz, uint32_t bpp, uint32_t link_khz, gpu_fdi_t *out)
{
    *out = (gpu_fdi_t){0};
    if (!khz || !bpp || !link_khz)
        return false;
    uint64_t need = (uint64_t)khz * bpp * 21u / 20u;
    uint64_t lane = (uint64_t)link_khz * 8u;
    out->lanes = (uint32_t)((need + lane - 1u) / lane);
    if (out->lanes < 1u)
        out->lanes = 1;
    if (out->lanes > 4u)
        return false;
    ratio((uint64_t)khz * bpp, (uint64_t)link_khz * out->lanes * 8u, &out->data_m, &out->data_n);
    ratio(khz, link_khz, &out->link_m, &out->link_n);
    return true;
}

/* The FDI link's clock from FDI_PLL_BIOS_0, as Linux reads it: (feedback + 2) * 10 MHz,
   270 MHz (2.7 GHz lanes) when the register says nothing sensible */
uint32_t gpu_fdi_link_khz(const gpu_ops_t *ops)
{
    uint32_t khz = ((ops->read(FDI_PLL_BIOS_0) & 0xFFu) + 2u) * 10000u;
    return khz >= 100000u && khz <= 300000u ? khz : 270000u;
}

/* The source scaled into the display keeping its shape, centred: bars left and right
   (pillarbox) or above and below (letterbox); even sizes, as Linux keeps them */
void gpu_fit(uint32_t source_width, uint32_t source_height, uint32_t width, uint32_t height, gpu_window_t *out)
{
    *out = (gpu_window_t){0, 0, width, height};
    if (!source_width || !source_height)
        return;
    uint64_t scaled_width = (uint64_t)width * source_height;  /* display width at the source's height */
    uint64_t scaled_height = (uint64_t)source_width * height; /* source width at the display's height */
    if (scaled_width > scaled_height)
    {
        uint32_t w = (uint32_t)(scaled_height / source_height);
        if (w & 1u)
            ++w;
        if (w > width)
            w = width;
        out->width = w;
        out->x = (width - w + 1u) / 2u;
    }
    else if (scaled_width < scaled_height)
    {
        uint32_t h = (uint32_t)(scaled_width / source_width);
        if (h & 1u)
            ++h;
        if (h > height)
            h = height;
        out->height = h;
        out->y = (height - h + 1u) / 2u;
    }
}

/* WM0 of a 32-bit plane: the FIFO lines (64 bytes) the pipe reads during Ironlake's level-0
   latency (0.7 us), two more as Linux adds, and four of margin */
uint32_t gpu_wm0(uint32_t khz)
{
    uint64_t bytes = ((uint64_t)khz * 4u * GPU_WM0_LATENCY + 9999u) / 10000u;
    uint32_t lines = (uint32_t)((bytes + 63u) / 64u) + 2u + 4u;
    return lines > 127u ? 127u : lines;
}

uint32_t gpu_output_check(const gpu_output_t *output, uint32_t link_khz, gpu_dpll_t *dpll, gpu_fdi_t *fdi)
{
    if (!gpu_port_register(output->port))
        return GPU_OUTPUT_PORT;
    const gpu_mode_t *m = &output->mode;
    uint32_t most = is_hdmi(output->port) ? GPU_HDMI_MOST_KHZ : GPU_DAC_MOST_KHZ;
    if ((m->flags & 0x80u) || !m->width || !m->height || m->width > 4096u || m->height > 4096u ||
        m->width < output->source_width || m->height < output->source_height || !m->hblank || !m->vblank ||
        m->hsync_offset + m->hsync_width > m->hblank || m->vsync_offset + m->vsync_width > m->vblank ||
        output->clock_khz < 25000u || output->clock_khz > most)
        return GPU_OUTPUT_MODE;
    if (output->port == GPU_PORT_LVDS ? !gpu_dpll_find_lvds(output->clock_khz, output->lvds_channels, dpll)
                                      : !gpu_dpll_find(output->clock_khz, dpll))
        return GPU_OUTPUT_DPLL;
    if (!gpu_fdi_plan(output->clock_khz, 24u, link_khz, fdi))
        return GPU_OUTPUT_FDI;
    return GPU_OUTPUT_OK;
}

/* ------------------------------------------------------------------ the sequence */

static uint32_t now_ms(const gpu_ops_t *ops, uint32_t *pauses_seen)
{
    return ops->milliseconds ? ops->milliseconds() : *pauses_seen;
}

/* Waits up to ms for the bits of reg to be set (or clear); at least one read */
static bool wait_bits(const gpu_ops_t *ops, uint32_t reg, uint32_t bits, bool set, uint32_t ms)
{
    uint32_t paused = 0, start = now_ms(ops, &paused);
    for (;;)
    {
        if (((ops->read(reg) & bits) == bits) == set)
            return true;
        if (now_ms(ops, &paused) - start >= ms)
            return false;
        ops->pause();
        ++paused;
    }
}

/* Waits up to ms for reg to differ from value */
static bool wait_bits_changed(const gpu_ops_t *ops, uint32_t reg, uint32_t value, uint32_t ms)
{
    uint32_t paused = 0, start = now_ms(ops, &paused);
    for (;;)
    {
        if (ops->read(reg) != value)
            return true;
        if (now_ms(ops, &paused) - start >= ms)
            return false;
        ops->pause();
        ++paused;
    }
}

/* Waits ms: pauses, or the clock when there is one */
static void wait_ms(const gpu_ops_t *ops, uint32_t ms)
{
    uint32_t paused = 0, start = now_ms(ops, &paused);
    while (now_ms(ops, &paused) - start < ms)
    {
        ops->pause();
        ++paused;
    }
}

/* Pipe A's register of one named here for pipe B: the CPU's pipe, FDI and the PCH's
   transcoder lie 0x1000 lower, the panel fitter 0x800; the PCH's DPLL, its dividers and FDI's
   clock pointer sit side by side */
static uint32_t on_pipe(uint32_t reg, bool a)
{
    if (!a)
        return reg;
    switch (reg)
    {
    case FDI_RXB_CHICKEN:
    case PCH_DPLL_B:
        return reg - 4u;
    case PCH_FPB0:
    case PCH_FPB1:
        return reg - 8u;
    case WM0_PIPEB:
        return WM0_PIPEA;
    case PFB_CTL_1:
    case PFB_WIN_POS:
    case PFB_WIN_SZ:
        return reg - 0x800u;
    default:
        return reg - 0x1000u;
    }
}

static void change(const gpu_ops_t *ops, uint32_t reg, uint32_t clear, uint32_t set)
{
    ops->write(reg, (ops->read(reg) & ~clear) | set);
}

/* The sync polarities of an EDID timing (digital separate sync: bit 2 vsync, bit 1 hsync
   positive); others are negative */
static uint32_t sync_bits(const gpu_mode_t *m)
{
    if ((m->flags & 0x18u) != 0x18u)
        return 0;
    return ((m->flags & 4u) ? SYNC_VSYNC_HIGH : 0) | ((m->flags & 2u) ? SYNC_HSYNC_HIGH : 0);
}

/* The timing registers from base (pipe B's or transcoder B's): totals, blanks and syncs, each
   value minus one, active in the low half */
static void write_timings(const gpu_ops_t *ops, uint32_t base, const gpu_mode_t *m)
{
    uint32_t htotal = m->width + m->hblank, vtotal = m->height + m->vblank;
    uint32_t hsync = m->width + m->hsync_offset, vsync = m->height + m->vsync_offset;
    ops->write(base + 0x00u, (m->width - 1u) | (htotal - 1u) << 16);
    ops->write(base + 0x04u, (m->width - 1u) | (htotal - 1u) << 16);
    ops->write(base + 0x08u, (hsync - 1u) | (hsync + m->hsync_width - 1u) << 16);
    ops->write(base + 0x0Cu, (m->height - 1u) | (vtotal - 1u) << 16);
    ops->write(base + 0x10u, (m->height - 1u) | (vtotal - 1u) << 16);
    ops->write(base + 0x14u, (vsync - 1u) | (vsync + m->vsync_width - 1u) << 16);
}

/* Stops what runs on a pipe (B, or A with a), from the registers (the firmware's clone of the
   panel as well as ours): the ports on it, the pipe, the panel fitter, FDI, the transcoder,
   the DPLL and FDI's PLLs, in Linux's order for Ironlake */
static void stop_pipe(const gpu_ops_t *ops, bool a)
{
#define R(reg) on_pipe(reg, a)
    uint32_t on_b = a ? 0u : LVDS_PIPE_B; /* the pipe-select bit of every port (bit 30) */
    /* the panel on the pipe: backlight and power off first, then its port */
    uint32_t lvds = ops->read(PCH_LVDS);
    if ((lvds & LVDS_PORT_EN) && (lvds & LVDS_PIPE_B) == on_b)
    {
        (void)gpu_panel_power(ops, false);
        ops->write(PCH_LVDS, lvds & ~LVDS_PORT_EN);
    }
    uint32_t adpa = ops->read(PCH_ADPA);
    if ((adpa & ADPA_DAC_ENABLE) && (adpa & ADPA_PIPE_B) == on_b)
        ops->write(PCH_ADPA, (adpa & ~ADPA_DAC_ENABLE) | ADPA_HSYNC_OFF | ADPA_VSYNC_OFF);
    for (uint32_t port = GPU_PORT_HDMIB; port <= GPU_PORT_HDMID; ++port)
    {
        uint32_t reg = gpu_port_register(port), value = ops->read(reg);
        if ((value & HDMI_ENABLE) && (value & HDMI_PIPE_B) == on_b)
        {
            ops->write(reg, value & ~HDMI_ENABLE);
            if (a)
                continue;
            /* Ironlake's PCH: a port left on transcoder B blocks transcoder A's DP port;
               Linux moves it back to A, enabling and disabling it there */
            value = (value & ~(HDMI_ENABLE | HDMI_PIPE_B)) | HDMI_ENABLE;
            ops->write(reg, value);
            ops->write(reg, value);
            ops->write(reg, value & ~HDMI_ENABLE);
        }
    }
    if (ops->read(R(PIPEBCONF)) & PIPE_ENABLE)
    {
        change(ops, R(PIPEBCONF), PIPE_ENABLE, 0);
        (void)wait_bits(ops, R(PIPEBCONF), PIPE_STATE, false, GPU_PIPE_WAIT_MS);
    }
    ops->write(R(PFB_CTL_1), 0);
    ops->write(R(PFB_WIN_POS), 0);
    ops->write(R(PFB_WIN_SZ), 0);
    /* FDI off, left at training pattern 1 */
    change(ops, R(FDI_TXB_CTL), FDI_TX_ENABLE, 0);
    change(ops, R(FDI_RXB_CTL), FDI_RX_ENABLE | FDI_RX_BPC_MASK, 0);
    ops->pause();
    ops->write(R(FDI_RXB_CHICKEN), FDI_CHICKEN_OVR);
    change(ops, R(FDI_TXB_CTL), FDI_TRAIN_MASK, FDI_TRAIN_PATTERN_1);
    change(ops, R(FDI_RXB_CTL), FDI_TRAIN_MASK, FDI_TRAIN_PATTERN_1);
    ops->pause();
    if (ops->read(R(TRANSBCONF)) & TRANS_ENABLE)
    {
        change(ops, R(TRANSBCONF), TRANS_ENABLE, 0);
        (void)wait_bits(ops, R(TRANSBCONF), TRANS_STATE, false, GPU_PIPE_WAIT_MS);
    }
    ops->write(R(PCH_DPLL_B), 0);
    ops->pause();
    /* FDI's PLLs: PCDclk back to the raw clock, TX PLL off, RX PLL off */
    change(ops, R(FDI_RXB_CTL), FDI_RX_PCDCLK, 0);
    change(ops, R(FDI_TXB_CTL), FDI_TX_PLL_ENABLE, 0);
    ops->pause();
    change(ops, R(FDI_RXB_CTL), FDI_RX_PLL_ENABLE, 0);
    ops->pause();
#undef R
}

static uint32_t fail(const gpu_ops_t *ops, gpu_output_state_t *state, uint32_t error)
{
    static const uint32_t seen[8] = {PIPEBCONF, PIPEBSTAT,  FDI_TXB_CTL, FDI_RXB_CTL,
                                     FDI_RXB_IIR, PCH_DPLL_B, TRANSBCONF, PIPEBFRMCOUNT};
    for (unsigned i = 0; i < 8; ++i)
        state->seen[i] = ops->read(on_pipe(seen[i], state->pipe_a));
    stop_pipe(ops, state->pipe_a);
    for (unsigned i = 0; i < 4; ++i)
        ops->write(i < 3 ? WM1_LP + 4u * i : WM1S_LP, state->wm_lp[i]);
    state->on = false;
    state->failed_at = error;
    return error;
}

/* FDI's training on Ironlake: pattern 1 until the receiver has bit lock, pattern 2 until it has
   symbol lock (each latched in FDI_RX_IIR and cleared by writing it back) */
static uint32_t train_fdi(const gpu_ops_t *ops, const gpu_fdi_t *fdi, bool a)
{
#define R(reg) on_pipe(reg, a)
    ops->write(R(FDI_RXB_TUSIZE1), ops->read(R(PIPEB_DATA_M1)) & TU_SIZE_MASK);
    change(ops, R(FDI_RXB_IMR), FDI_RX_BIT_LOCK | FDI_RX_SYMBOL_LOCK, 0);
    ops->pause();
    change(ops, R(FDI_TXB_CTL), FDI_WIDTH_MASK | FDI_TRAIN_MASK, FDI_WIDTH(fdi->lanes) | FDI_TRAIN_PATTERN_1 | FDI_TX_ENABLE);
    change(ops, R(FDI_RXB_CTL), FDI_TRAIN_MASK, FDI_TRAIN_PATTERN_1 | FDI_RX_ENABLE);
    ops->pause();
    /* Ironlake: the clock pointer after FDI is on */
    ops->write(R(FDI_RXB_CHICKEN), FDI_CHICKEN_OVR);
    ops->write(R(FDI_RXB_CHICKEN), FDI_CHICKEN_OVR | FDI_CHICKEN_EN);
    bool locked = false;
    for (uint32_t i = 0; i < GPU_FDI_TRIES && !locked; ++i)
    {
        uint32_t iir = ops->read(R(FDI_RXB_IIR));
        if (iir & FDI_RX_BIT_LOCK)
        {
            ops->write(R(FDI_RXB_IIR), iir | FDI_RX_BIT_LOCK);
            locked = true;
        }
        else
            ops->pause();
    }
    if (!locked)
        return GPU_OUTPUT_TRAIN1;
    change(ops, R(FDI_TXB_CTL), FDI_TRAIN_MASK, FDI_TRAIN_PATTERN_2);
    change(ops, R(FDI_RXB_CTL), FDI_TRAIN_MASK, FDI_TRAIN_PATTERN_2);
    ops->pause();
    for (uint32_t i = 0; i < GPU_FDI_TRIES; ++i)
    {
        uint32_t iir = ops->read(R(FDI_RXB_IIR));
        if (iir & FDI_RX_SYMBOL_LOCK)
        {
            ops->write(R(FDI_RXB_IIR), iir | FDI_RX_SYMBOL_LOCK);
            return GPU_OUTPUT_OK;
        }
        ops->pause();
    }
    return GPU_OUTPUT_TRAIN2;
#undef R
}

static uint32_t enable(const gpu_ops_t *ops, const gpu_output_t *output, gpu_output_state_t *state);

uint32_t gpu_output_enable(const gpu_ops_t *ops, const gpu_output_t *output, gpu_output_state_t *state)
{
    uint32_t start = ops->milliseconds ? ops->milliseconds() : 0;
    uint32_t error = enable(ops, output, state);
    state->took_ms = ops->milliseconds ? ops->milliseconds() - start : 0;
    return error;
}

static uint32_t enable(const gpu_ops_t *ops, const gpu_output_t *output, gpu_output_state_t *state)
{
    bool a = output->pipe_a;
#define R(reg) on_pipe(reg, a)
    uint32_t on_b = a ? 0u : HDMI_PIPE_B; /* the pipe-select bit of every port (bit 30) */
    *state = (gpu_output_state_t){0};
    state->port = output->port;
    state->pipe_a = a;
    for (unsigned i = 0; i < 4; ++i)
        state->wm_lp[i] = ops->read(i < 3 ? WM1_LP + 4u * i : WM1S_LP);
    uint32_t error = gpu_output_check(output, gpu_fdi_link_khz(ops), &state->dpll, &state->fdi);
    if (error)
    {
        state->failed_at = error;
        return error;
    }
    uint32_t port_reg = gpu_port_register(output->port);
    /* a port of the other pipe (the panel's, A, for pipe B) is not taken away from it */
    uint32_t port_now = ops->read(port_reg);
    bool port_on_other = output->port == GPU_PORT_VGA    ? (port_now & ADPA_DAC_ENABLE) && (port_now & ADPA_PIPE_B) != on_b
                         : output->port == GPU_PORT_LVDS ? (port_now & LVDS_PORT_EN) && (port_now & LVDS_PIPE_B) != on_b
                                                         : (port_now & HDMI_ENABLE) && (port_now & HDMI_PIPE_B) != on_b;
    if (port_on_other)
    {
        state->failed_at = GPU_OUTPUT_BUSY;
        return GPU_OUTPUT_BUSY;
    }
    /* whatever the firmware left on the pipe (a clone of the panel on B) goes first */
    stop_pipe(ops, a);
    const gpu_mode_t *m = &output->mode;
    gpu_fit(output->source_width, output->source_height, m->width, m->height, &state->window);

    /* the PCH's non-spread reference clock feeds the DPLL */
    state->dref = ops->read(PCH_DREF_CONTROL);
    if ((state->dref & DREF_NONSPREAD_MASK) == 0)
    {
        ops->write(PCH_DREF_CONTROL, state->dref | DREF_NONSPREAD_ENABLE);
        ops->pause();
    }
    /* the DPLL first: the pipe runs on its clock (Linux of Ironlake's time started it in the
       mode set, before the pipe; it may start any time before the transcoder). A pipe
       without a clock does not start, and reading its registers then stalls. */
    ops->write(R(PCH_FPB0), gpu_dpll_fp(&state->dpll));
    ops->write(R(PCH_FPB1), gpu_dpll_fp(&state->dpll));
    /* the panel's pins are on before its DPLL (Intel's and Linux's exception to "the port
       last"): the firmware's channel and color-depth bits are kept */
    bool lvds = output->port == GPU_PORT_LVDS;
    uint32_t lvds_value = 0;
    if (lvds)
    {
        port_now = ops->read(PCH_LVDS);
        uint32_t channels = output->lvds_channels ? output->lvds_channels : state->dpll.p2 == 7u ? 2u : 1u;
        lvds_value = (port_now & LVDS_KEEP) | LVDS_A0A2_POWER | (channels == 2u ? LVDS_CLKB_POWER | LVDS_B0B3_POWER : 0u);
        if (!(sync_bits(&output->mode) & SYNC_HSYNC_HIGH))
            lvds_value |= LVDS_HSYNC_LOW;
        if (!(sync_bits(&output->mode) & SYNC_VSYNC_HIGH))
            lvds_value |= LVDS_VSYNC_LOW;
        lvds_value |= on_b | LVDS_PORT_EN;
        ops->write(PCH_LVDS, lvds_value);
        ops->pause();
    }
    uint32_t dpll = lvds ? gpu_dpll_control_lvds(&state->dpll) : gpu_dpll_control(&state->dpll, is_hdmi(output->port));
    ops->write(R(PCH_DPLL_B), dpll);
    ops->pause();
    ops->write(R(PCH_DPLL_B), dpll); /* again once the clock is stable, as Linux does */
    ops->pause();
    /* the port, still off, on the pipe (Linux's pre_enable of HDMI) */
    uint32_t sync = sync_bits(m);
    uint32_t hdmi = HDMI_ENCODING_TMDS | sync | on_b; /* DVI signalling, 8 bits a color */
    if (is_hdmi(output->port))
        ops->write(port_reg, hdmi);
    /* the CPU side: timings, the desktop's size, FDI's M/N */
    write_timings(ops, R(HTOTAL_B), m);
    ops->write(R(VSYNCSHIFT_B), 0);
    ops->write(R(PIPEBSRC), (output->source_width - 1u) << 16 | (output->source_height - 1u));
    ops->write(R(PIPEB_DATA_M1), TU_SIZE_64 | state->fdi.data_m);
    ops->write(R(PIPEB_DATA_N1), state->fdi.data_n);
    ops->write(R(PIPEB_LINK_M1), state->fdi.link_m);
    ops->write(R(PIPEB_LINK_N1), state->fdi.link_n);
    /* FDI's PLLs, before the pipe: RX PLL (lanes, 8 bits a color), PCDclk, TX PLL */
    change(ops, R(FDI_RXB_CTL), FDI_WIDTH_MASK | FDI_RX_BPC_MASK, FDI_WIDTH(state->fdi.lanes) | FDI_RX_PLL_ENABLE);
    ops->pause();
    change(ops, R(FDI_RXB_CTL), 0, FDI_RX_PCDCLK);
    ops->pause();
    if (!(ops->read(R(FDI_TXB_CTL)) & FDI_TX_PLL_ENABLE))
    {
        change(ops, R(FDI_TXB_CTL), 0, FDI_TX_PLL_ENABLE);
        ops->pause();
    }
    /* the panel fitter scales the desktop into the window (unless they are of one size) */
    if (m->width != output->source_width || m->height != output->source_height)
    {
        ops->write(R(PFB_CTL_1), PF_ENABLE | PF_FILTER_MED_3X3);
        ops->write(R(PFB_WIN_POS), state->window.x << 16 | state->window.y);
        ops->write(R(PFB_WIN_SZ), state->window.width << 16 | state->window.height);
    }
    /* watermarks: WM0 for the pipe; the low-power ones off while two pipes run */
    uint32_t wm = gpu_wm0(output->clock_khz);
    ops->write(R(WM0_PIPEB), wm << 16 | 8u);
    for (unsigned i = 0; i < 4; ++i)
        ops->write(i < 3 ? WM1_LP + 4u * i : WM1S_LP, state->wm_lp[i] & ~WM_LP_ENABLE);
    /* the pipe: 8 bits a color, progressive */
    /* No wait for the pipe's state bit: on Ironlake it comes up only once FDI carries the
       pipe's pixels, so like Linux (intel_enable_transcoder) the training follows at once;
       the frame counter at the end says whether the pipe runs. */
    ops->write(R(PIPEBCONF), PIPE_ENABLE);
    ops->pause();
    /* the PCH side */
    error = train_fdi(ops, &state->fdi, a);
    if (error)
        return fail(ops, state, error);
    for (uint32_t i = 0; i < 6; ++i)
        ops->write(R(TRANS_HTOTAL_B) + 4u * i, ops->read(R(HTOTAL_B) + 4u * i));
    ops->write(R(TRANS_VSYNCSHIFT_B), ops->read(R(VSYNCSHIFT_B)));
    /* FDI's normal pattern with enhanced framing */
    change(ops, R(FDI_TXB_CTL), FDI_TRAIN_MASK, FDI_TRAIN_NONE | FDI_TX_ENHANCE_FRAME);
    change(ops, R(FDI_RXB_CTL), FDI_TRAIN_MASK, FDI_TRAIN_NONE | FDI_RX_ENHANCE_FRAME);
    ops->pause();
    change(ops, R(TRANSBCONF), TRANS_START_DELAY_MASK | TRANS_BPC_MASK | TRANS_INTERLACE_MASK, TRANS_ENABLE);
    if (!wait_bits(ops, R(TRANSBCONF), TRANS_STATE, true, GPU_PIPE_WAIT_MS))
        return fail(ops, state, GPU_OUTPUT_TRANSCODER);
    /* the port */
    if (output->port == GPU_PORT_VGA)
        ops->write(PCH_ADPA, (port_now & ADPA_HOTPLUG_KEEP) | sync | on_b | ADPA_DAC_ENABLE);
    else if (lvds)
        ops->write(PCH_LVDS, lvds_value);
    else
    {
        /* twice: Ironlake may drop the first write */
        ops->write(port_reg, hdmi | HDMI_ENABLE);
        ops->write(port_reg, hdmi | HDMI_ENABLE);
    }
    /* two frames, then the pipe must be counting */
    wait_ms(ops, 40);
    uint32_t frame = ops->read(R(PIPEBFRMCOUNT));
    if (!wait_bits_changed(ops, R(PIPEBFRMCOUNT), frame, GPU_PIPE_WAIT_MS))
        return fail(ops, state, GPU_OUTPUT_FRAMES);
    if (lvds)
    {
        /* the panel's power through its sequencer, then the backlight's PWM on the pipe (both
           sides; the duty is the driver's level). Pipe B keeps a PWM that already runs, as it
           did when that was tried on the laptop; pipe A takes it over from B. */
        if (!gpu_panel_power(ops, true))
            return fail(ops, state, GPU_OUTPUT_PANEL);
        uint32_t cpu = ops->read(BLC_PWM_CPU_CTL2), select = a ? 0u : BLM_PIPE_B;
        if (!(cpu & BLM_PWM_ENABLE) || (a && (cpu & BLM_PIPE_B)))
        {
            cpu &= ~(BLM_PWM_ENABLE | BLM_PIPE_B);
            ops->write(BLC_PWM_CPU_CTL2, cpu | select);
            ops->write(BLC_PWM_CPU_CTL2, cpu | select | BLM_PWM_ENABLE);
        }
        change(ops, BLC_PWM_PCH_CTL1, BLM_PCH_OVERRIDE, BLM_PWM_ENABLE);
    }
    state->on = true;
    return GPU_OUTPUT_OK;
#undef R
}

/* The firmware's output on pipe A (a monitor on port) from its registers: the timings, the sync
   polarities of the port and the clock of PCH DPLL A, so that it can be started again as it was */
bool gpu_output_of_pipe_a(const gpu_ops_t *ops, uint32_t port, gpu_output_t *out)
{
    *out = (gpu_output_t){0};
    uint32_t dpll = ops->read(on_pipe(PCH_DPLL_B, true)), fp = ops->read(on_pipe(PCH_FPB0, true));
    uint32_t p1_bits = dpll >> DPLL_P1_SHIFT & 0xFFu;
    uint32_t port_reg = gpu_port_register(port);
    if (!(dpll & DPLL_VCO_ENABLE) || !p1_bits || !port_reg || port == GPU_PORT_LVDS)
        return false;
    uint32_t p1 = 1;
    while (!(p1_bits & 1u))
    {
        p1_bits >>= 1;
        ++p1;
    }
    uint32_t p2 = (dpll & DPLL_P2_DIV_5) ? 5u : 10u;
    uint32_t n = fp >> 16 & 0x3Fu, m1 = fp >> 8 & 0x3Fu, m2 = fp & 0x3Fu;
    uint64_t vco = (uint64_t)GPU_DPLL_REFCLK_KHZ * (5u * (m1 + 2u) + m2 + 2u) / (n + 2u);
    out->clock_khz = (uint32_t)(vco / (p1 * p2));
    uint32_t base = on_pipe(HTOTAL_B, true);
    uint32_t h = ops->read(base), hs = ops->read(base + 0x08u), v = ops->read(base + 0x0Cu), vs = ops->read(base + 0x14u);
    uint32_t width = (h & 0xFFFu) + 1u, htotal = (h >> 16 & 0x1FFFu) + 1u;
    uint32_t height = (v & 0xFFFu) + 1u, vtotal = (v >> 16 & 0x1FFFu) + 1u;
    uint32_t hstart = (hs & 0x1FFFu) + 1u, hend = (hs >> 16 & 0x1FFFu) + 1u;
    uint32_t vstart = (vs & 0x1FFFu) + 1u, vend = (vs >> 16 & 0x1FFFu) + 1u;
    if (htotal <= width || vtotal <= height || hstart < width || hend <= hstart || vstart < height || vend <= vstart)
        return false;
    uint32_t sync = ops->read(port_reg);
    out->port = port;
    out->mode = (gpu_mode_t){.width = width, .hblank = htotal - width, .height = height, .vblank = vtotal - height,
                             .hsync_offset = hstart - width, .hsync_width = hend - hstart,
                             .vsync_offset = vstart - height, .vsync_width = vend - vstart,
                             .flags = 0x18u | ((sync & SYNC_VSYNC_HIGH) ? 4u : 0u) | ((sync & SYNC_HSYNC_HIGH) ? 2u : 0u)};
    uint32_t source = ops->read(on_pipe(PIPEBSRC, true));
    out->source_width = (source >> 16 & 0xFFFu) + 1u;
    out->source_height = (source & 0xFFFu) + 1u;
    out->pipe_a = true;
    return out->clock_khz >= 20000u && width >= 640u && height >= 480u;
}

void gpu_output_disable(const gpu_ops_t *ops, gpu_output_state_t *state)
{
    stop_pipe(ops, state->pipe_a);
    for (unsigned i = 0; i < 4; ++i)
        ops->write(i < 3 ? WM1_LP + 4u * i : WM1S_LP, state->wm_lp[i]);
    state->on = false;
}

/* ------------------------------------------------------------------ the panel's power */

bool gpu_panel_powered(const gpu_ops_t *ops)
{
    return (ops->read(PCH_PP_STATUS) & PP_ON) != 0;
}

/* Off: the backlight, then the panel; on: the panel, then the backlight. The sequencer keeps
   the panel's own delays (a cycle may take half a second); the key in the high half unlocks
   the register. */
bool gpu_panel_power(const gpu_ops_t *ops, bool on)
{
    uint32_t control = (ops->read(PCH_PP_CONTROL) & 0xFFFFu) | PP_UNLOCK;
    if (on)
    {
        ops->write(PCH_PP_CONTROL, control | PP_POWER_ON);
        bool ok = wait_bits(ops, PCH_PP_STATUS, PP_ON, true, GPU_PANEL_WAIT_MS);
        ops->write(PCH_PP_CONTROL, control | PP_POWER_ON | PP_BACKLIGHT);
        return ok;
    }
    ops->write(PCH_PP_CONTROL, control & ~PP_BACKLIGHT);
    ops->write(PCH_PP_CONTROL, control & ~(PP_BACKLIGHT | PP_POWER_ON));
    return wait_bits(ops, PCH_PP_STATUS, PP_ON, false, GPU_PANEL_WAIT_MS);
}
