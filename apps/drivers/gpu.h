#ifndef SYTEM_GPU_H
#define SYTEM_GPU_H
#include <stdbool.h>
#include <stdint.h>

/* The logic of GPU.DRV (gpu_core.c) without the system: registers come through gpu_ops_t, so
   tools/tests/test_gpu.c runs it against a simulated chip on the host. Register numbers are those
   of Ironlake (Intel's Gen5 documentation, volume 3: display registers). */

/* GMBUS of the PCH */
#define GMBUS0 0xC5100u /* clock select and pin pair */
#define GMBUS1 0xC5104u /* command and status */
#define GMBUS2 0xC5108u /* status */
#define GMBUS3 0xC510Cu /* data */
#define GMBUS_RATE_100K (0u << 8)
#define GMBUS_SW_CLR_INT (1u << 31)
#define GMBUS_SW_RDY (1u << 30)
#define GMBUS_CYCLE_WAIT (1u << 25)
#define GMBUS_CYCLE_INDEX (2u << 25)
#define GMBUS_CYCLE_STOP (4u << 25)
#define GMBUS_BYTE_COUNT_SHIFT 16
#define GMBUS_SLAVE_INDEX_SHIFT 8
#define GMBUS_READ 1u
#define GMBUS_HW_WAIT_PHASE (1u << 14)
#define GMBUS_HW_RDY (1u << 11)
#define GMBUS_SATOER (1u << 10) /* no answer (NAK) */
#define GMBUS_ACTIVE (1u << 9)
/* Polls of at least 1 ms while waiting for GMBUS (Linux waits 50 ms): 128 bytes at 100 kHz take
   about 13 ms, and a port without a display must not hold the start for seconds */
#define GMBUS_POLLS 50u
#define GMBUS_TRIES 3u /* DDC misses now and then: each block is read up to this often */
#define EDID_ADDRESS 0x50u

/* Pipes, planes and panel fitters */
#define PIPEASRC 0x6001Cu
#define PIPEBSRC 0x6101Cu
#define PFA_WIN_POS 0x68070u
#define PFA_WIN_SZ 0x68074u
#define PFA_CTL_1 0x68080u
#define PFB_WIN_POS 0x68870u
#define PFB_WIN_SZ 0x68874u
#define PFB_CTL_1 0x68880u
#define PF_ENABLE (1u << 31)
#define PIPEACONF 0x70008u
#define PIPEBCONF 0x71008u
#define PIPE_ENABLE (1u << 31)
#define PIPEAFRMCOUNT 0x70040u
#define PIPEBFRMCOUNT 0x71040u
#define DSPACNTR 0x70180u
#define DSPALINOFF 0x70184u
#define DSPASTRIDE 0x70188u
#define DSPASURF 0x7019Cu
#define DSPATILEOFF 0x701A4u
#define DSPBCNTR 0x71180u
#define DSPBLINOFF 0x71184u
#define DSPBSTRIDE 0x71188u
#define DSPBSURF 0x7119Cu
#define DSPBTILEOFF 0x711A4u
#define DISPLAY_PLANE_ENABLE (1u << 31)

/* Backlight */
#define BLC_PWM_CPU_CTL 0x48254u
#define BLC_PWM_PCH_CTL2 0xC8254u
#define BLC_PWM_CPU_CTL2 0x48250u
#define BLC_PWM_PCH_CTL1 0xC8250u
#define BLM_PWM_ENABLE (1u << 31) /* CPU_CTL2 and PCH_CTL1 */
#define BLM_PIPE_B (1u << 29)     /* CPU_CTL2: the PWM follows pipe B */
#define BLM_PCH_OVERRIDE (1u << 30)
#define BACKLIGHT_LEAST 5u

#define GPU_SAVED 8u

typedef struct
{
    uint32_t (*read)(uint32_t reg);
    void (*write)(uint32_t reg, uint32_t value);
    void (*pause)(void); /* about a millisecond */
    /* a clock in milliseconds, or 0: waits then count pauses. Waits for a pipe go by it,
       since a register of a pipe without a clock may take long to read. */
    uint32_t (*milliseconds)(void);
} gpu_ops_t;

typedef struct
{
    const char *name;
    uint32_t reg;
} gpu_named_t;

typedef struct
{
    uint32_t pin;
    const char *name;
} gpu_pin_t;

typedef struct
{
    uint32_t width, hblank, height, vblank;
    uint32_t hsync_offset, hsync_width, vsync_offset, vsync_width;
    uint32_t flags;
} gpu_mode_t;

typedef struct
{
    char maker[4];
    char name[14];
    uint16_t product;
    uint32_t year;
    uint32_t width_cm, height_cm;
    bool digital;
    uint32_t extensions;
    uint32_t clock_khz; /* of the preferred mode; 0 when there is none */
    gpu_mode_t mode;
} gpu_edid_t;

typedef struct
{
    bool active, fitted, plane;
    uint32_t width, height, htotal, vtotal; /* what the pipe sends to the display */
    uint32_t source_width, source_height;   /* what the plane gives it */
    uint32_t stride, surface;
} gpu_pipe_t;

typedef struct
{
    uint32_t width, height, stride;
    uint32_t source; /* PIPExSRC */
} gpu_plan_t;

const gpu_named_t *gpu_named(unsigned *count);
const gpu_pin_t *gpu_pins(unsigned *count);
bool gpu_gmbus_read(const gpu_ops_t *ops, uint32_t pin, uint32_t offset, uint8_t *data, uint32_t count);
bool gpu_gmbus_probe(const gpu_ops_t *ops, uint32_t pin);
bool gpu_edid_valid(const uint8_t edid[128]);
bool gpu_edid_parse(const uint8_t edid[128], gpu_edid_t *out);
void gpu_pipe_mode(const gpu_ops_t *ops, uint32_t pipe, gpu_pipe_t *out);
bool gpu_backlight(const gpu_ops_t *ops, uint32_t *maximum, uint32_t *duty);
uint32_t gpu_backlight_set(const gpu_ops_t *ops, uint32_t percent);
uint32_t gpu_backlight_percent(const gpu_ops_t *ops);
/* Power saving: the level the panel shows when dimmed on battery (percent of level, at least
   BACKLIGHT_LEAST), the level that shows a wanted percent while dimmed (for the slider), and
   whether the keyboard and mouse rested long enough for the screens to go dark (0: never) */
uint32_t gpu_dimmed_level(uint32_t level, uint32_t percent);
uint32_t gpu_undimmed_level(uint32_t shown, uint32_t percent);
bool gpu_rested(uint32_t minutes, uint32_t idle_ms);
bool gpu_native_plan(const gpu_pipe_t *pipe, uint32_t aperture_mib, uint32_t surface_offset, gpu_plan_t *plan);
void gpu_native_apply(const gpu_ops_t *ops, uint32_t pipe, const gpu_plan_t *plan);
void gpu_native_save(const gpu_ops_t *ops, uint32_t pipe, uint32_t saved[GPU_SAVED]);
void gpu_native_restore(const gpu_ops_t *ops, uint32_t pipe, const uint32_t saved[GPU_SAVED]);
bool gpu_pipe_runs(const gpu_ops_t *ops, uint32_t pipe, uint32_t pauses);
/* ------------------------------------------------------------------ external displays
   (gpu_output.c): pipe B drives a monitor on VGA or HDMI through the PCH (FDI link B, PCH
   transcoder B, PCH DPLL B); its plane shows the desktop the panel shows, scaled to the monitor
   by panel fitter B keeping the shape (mirroring). */

/* The CPU side of pipe B */
#define HTOTAL_B 0x61000u
#define VSYNCSHIFT_B 0x61028u
#define PIPEB_DATA_M1 0x61030u
#define PIPEB_DATA_N1 0x61034u
#define PIPEB_LINK_M1 0x61040u
#define PIPEB_LINK_N1 0x61044u
#define TU_SIZE_64 (63u << 25)
#define TU_SIZE_MASK (63u << 25)
#define FDI_TXB_CTL 0x61100u
#define FDI_TX_ENABLE (1u << 31)
#define FDI_TRAIN_MASK (3u << 28) /* also FDI_TRAIN_NONE */
#define FDI_TRAIN_PATTERN_1 (0u << 28)
#define FDI_TRAIN_PATTERN_2 (1u << 28)
#define FDI_TRAIN_NONE (3u << 28)
#define FDI_WIDTH_MASK (7u << 19)
#define FDI_WIDTH(lanes) (((lanes) - 1u) << 19)
#define FDI_TX_ENHANCE_FRAME (1u << 18)
#define FDI_TX_PLL_ENABLE (1u << 14)
#define FDI_PLL_BIOS_0 0x46000u /* bits 7:0: the FDI link's feedback clock */
#define PF_FILTER_MED_3X3 (1u << 23)
#define PIPE_STATE (1u << 30)
#define PIPEBSTAT 0x71024u
/* Watermarks: WM0 of each pipe (primary 31:16, sprite 15:8, cursor 7:0) and the low-power
   ones, which must be off while two pipes run */
#define WM0_PIPEA 0x45100u
#define WM0_PIPEB 0x45104u
#define WM1_LP 0x45108u
#define WM2_LP 0x4510Cu
#define WM3_LP 0x45110u
#define WM1S_LP 0x45120u
#define WM_LP_ENABLE (1u << 31)
/* The PCH */
#define FDI_RXB_CHICKEN 0xC2010u
#define FDI_CHICKEN_OVR (1u << 1)
#define FDI_CHICKEN_EN (1u << 0)
#define PCH_DPLL_B 0xC6018u
#define PCH_FPB0 0xC6048u
#define PCH_FPB1 0xC604Cu
#define DPLL_VCO_ENABLE (1u << 31)
#define DPLL_SDVO_HIGH_SPEED (1u << 30)
#define DPLL_MODE_DAC_SERIAL (1u << 26)
#define DPLL_P2_DIV_5 (1u << 24)
#define DPLL_P1_SHIFT 16
#define FP_CB_TUNE (3u << 22)
#define PCH_DREF_CONTROL 0xC6200u
#define DREF_NONSPREAD_MASK (3u << 9)
#define DREF_NONSPREAD_ENABLE (2u << 9)
#define PCH_PP_STATUS 0xC7200u
#define PCH_PP_CONTROL 0xC7204u
#define PP_ON (1u << 31)       /* PP_STATUS */
#define PP_POWER_ON (1u << 0)  /* PP_CONTROL */
#define PP_BACKLIGHT (1u << 2) /* PP_CONTROL */
#define PP_UNLOCK (0xABCDu << 16)
#define TRANS_HTOTAL_B 0xE1000u
#define TRANS_VSYNCSHIFT_B 0xE1028u
#define PCH_ADPA 0xE1100u
#define ADPA_DAC_ENABLE (1u << 31)
#define ADPA_PIPE_B (1u << 30)
#define ADPA_HOTPLUG_KEEP 0x03FE0000u /* the CRT hotplug bits but its force trigger */
#define ADPA_HSYNC_OFF (1u << 11)
#define ADPA_VSYNC_OFF (1u << 10)
#define PCH_HDMIB 0xE1140u
#define PCH_HDMIC 0xE1150u
#define PCH_HDMID 0xE1160u
#define HDMI_ENABLE (1u << 31)
#define HDMI_PIPE_B (1u << 30)
#define HDMI_ENCODING_TMDS (2u << 10)
#define HDMI_DETECTED (1u << 2)
#define PCH_LVDS 0xE1180u
#define LVDS_PORT_EN (1u << 31)
#define LVDS_PIPE_B (1u << 30)
#define LVDS_VSYNC_LOW (1u << 21)
#define LVDS_HSYNC_LOW (1u << 20)
#define LVDS_A0A2_POWER (3u << 8) /* channel A's clock and data pairs 0 to 2 */
#define LVDS_A3_POWER (3u << 6)   /* pair 3: 8 bits a color */
#define LVDS_CLKB_POWER (3u << 4) /* channel B (dual channel) */
#define LVDS_B0B3_POWER (3u << 2)
#define LVDS_KEEP (LVDS_A3_POWER | LVDS_CLKB_POWER | LVDS_B0B3_POWER | (1u << 15)) /* and the border */
#define DPLL_MODE_LVDS (2u << 26)
#define DPLL_LVDS_P2_7 (1u << 24) /* else 14 */
#define GPU_LVDS_DUAL_KHZ 112000u /* a single channel carries at most this */
#define SYNC_VSYNC_HIGH (1u << 4) /* ADPA and HDMI */
#define SYNC_HSYNC_HIGH (1u << 3)
#define SDEISR 0xC4000u /* live hotplug state: HDMI B, C, D at bits 8, 9, 10 */
#define PCH_PORT_HOTPLUG 0xC4030u /* hotplug detection on: HDMI B, C, D at bits 4, 12, 20 */
#define TRANSBCONF 0xF1008u
#define TRANS_ENABLE (1u << 31)
#define TRANS_STATE (1u << 30)
#define TRANS_START_DELAY_MASK (3u << 27)
#define TRANS_INTERLACE_MASK (7u << 21)
#define TRANS_BPC_MASK (7u << 5)
#define FDI_RXB_CTL 0xF100Cu
#define FDI_RX_ENABLE (1u << 31)
#define FDI_RX_BPC_MASK (7u << 16)
#define FDI_RX_PLL_ENABLE (1u << 13)
#define FDI_RX_ENHANCE_FRAME (1u << 6)
#define FDI_RX_PCDCLK (1u << 4)
#define FDI_RXB_IIR 0xF1014u
#define FDI_RXB_IMR 0xF1018u
#define FDI_RX_BIT_LOCK (1u << 8)
#define FDI_RX_SYMBOL_LOCK (1u << 9)
#define FDI_RXB_TUSIZE1 0xF1030u

#define GPU_DPLL_REFCLK_KHZ 120000u
#define GPU_HDMI_MOST_KHZ 165000u /* single-link TMDS */
#define GPU_DAC_MOST_KHZ 350000u
#define GPU_FDI_TRIES 5u
#define GPU_PIPE_WAIT_MS 100u /* the longest wait for a pipe or transcoder to start or stop */
#define GPU_PANEL_WAIT_MS 2000u
#define GPU_WM0_LATENCY 7u /* tenths of a microsecond, Ironlake's level 0 */

/* The ports of an external display; each has its own GMBUS pin */
enum
{
    GPU_PORT_NONE = 0,
    GPU_PORT_VGA,
    GPU_PORT_HDMIB,
    GPU_PORT_HDMIC,
    GPU_PORT_HDMID,
    GPU_PORT_LVDS, /* the laptop's panel, when the firmware gave pipe A to a monitor */
    GPU_PORTS
};

/* The PCH DPLL: dot = 120 MHz * (5 * (m1 + 2) + m2 + 2) / (n + 2) / (p1 * p2) */
typedef struct
{
    uint32_t n, m1, m2, p1, p2;
    uint32_t vco_khz, dot_khz;
} gpu_dpll_t;

/* The FDI link of a mode: lanes and the data and link M/N ratios */
typedef struct
{
    uint32_t lanes;
    uint32_t data_m, data_n, link_m, link_n;
} gpu_fdi_t;

/* Where the panel fitter puts the source in the display's mode */
typedef struct
{
    uint32_t x, y, width, height;
} gpu_window_t;

/* An external display to drive: the port, the monitor's mode and the desktop's size */
typedef struct
{
    uint32_t port;
    gpu_mode_t mode;
    uint32_t clock_khz;
    uint32_t source_width, source_height;
    uint32_t lvds_channels; /* LVDS: 1 or 2, 0 decides by the clock */
    bool pipe_a;            /* on pipe A instead of B (the panel back on A, after a monitor) */
} gpu_output_t;

/* What gpu_output_enable changes that disabling gives back */
typedef struct
{
    bool on;
    bool pipe_a; /* the output's pipe */
    uint32_t port;
    uint32_t wm_lp[4];  /* WM1_LP, WM2_LP, WM3_LP, WM1S_LP */
    uint32_t dref;      /* PCH_DREF_CONTROL before */
    gpu_dpll_t dpll;
    gpu_fdi_t fdi;
    gpu_window_t window;
    uint32_t failed_at; /* the step that failed (GPU_OUTPUT_*) */
    uint32_t took_ms;   /* how long gpu_output_enable took */
    /* at a failure, before anything is stopped: PIPEBCONF, PIPEBSTAT, FDI_TXB_CTL,
       FDI_RXB_CTL, FDI_RXB_IIR, PCH_DPLL_B, TRANSBCONF, PIPEBFRMCOUNT */
    uint32_t seen[8];
} gpu_output_state_t;

enum
{
    GPU_OUTPUT_OK = 0,
    GPU_OUTPUT_PORT,      /* no such port */
    GPU_OUTPUT_MODE,      /* interlaced, too small for the desktop or out of the port's clocks */
    GPU_OUTPUT_DPLL,      /* no dividers for the clock */
    GPU_OUTPUT_FDI,       /* the FDI link cannot carry the mode */
    GPU_OUTPUT_BUSY,      /* pipe B, its transcoder or the port is in use */
    GPU_OUTPUT_PIPE,      /* pipe B did not start */
    GPU_OUTPUT_TRAIN1,    /* FDI training: no bit lock */
    GPU_OUTPUT_TRAIN2,    /* FDI training: no symbol lock */
    GPU_OUTPUT_TRANSCODER, /* PCH transcoder B did not start */
    GPU_OUTPUT_FRAMES,    /* pipe B counts no frames */
    GPU_OUTPUT_PANEL,     /* the panel's power did not come on */
    GPU_OUTPUT_ERRORS
};

const char *gpu_output_error(uint32_t error);
const char *gpu_port_name(uint32_t port);
uint32_t gpu_port_pin(uint32_t port);
uint32_t gpu_port_register(uint32_t port);
bool gpu_dpll_find(uint32_t khz, gpu_dpll_t *out);
uint32_t gpu_dpll_fp(const gpu_dpll_t *dpll);
uint32_t gpu_dpll_control(const gpu_dpll_t *dpll, bool hdmi);
/* LVDS: Linux's limits for Ironlake's panels (single channel: n 1-2, m 79-118, p 28-112 with
   p2 14; dual: n 1-3, m 79-127, p 14-56 with p2 7; p1 2-8) */
bool gpu_dpll_find_lvds(uint32_t khz, uint32_t channels, gpu_dpll_t *out);
uint32_t gpu_dpll_control_lvds(const gpu_dpll_t *dpll);
/* The LVDS register's channels as the firmware set them up: 2, 1, or 0 when it says nothing */
uint32_t gpu_lvds_channels(uint32_t lvds);
/* The external port (VGA or HDMI) that pipe A drives, GPU_PORT_NONE when none does */
uint32_t gpu_port_on_pipe_a(const gpu_ops_t *ops);
bool gpu_fdi_plan(uint32_t khz, uint32_t bpp, uint32_t link_khz, gpu_fdi_t *out);
uint32_t gpu_fdi_link_khz(const gpu_ops_t *ops);
void gpu_fit(uint32_t source_width, uint32_t source_height, uint32_t width, uint32_t height, gpu_window_t *out);
uint32_t gpu_wm0(uint32_t khz);
/* The ports this chip has, as bits 1 << GPU_PORT_*: VGA always, HDMI B to D when their port
   register says the port is there (its strap), as Linux decides */
uint32_t gpu_ports_present(const gpu_ops_t *ops);
/* Whether a monitor is on port: for HDMI with the PCH's hotplug detection on, its live bit (one
   register read); otherwise a quick GMBUS look (*hotplug says which) */
bool gpu_port_connected(const gpu_ops_t *ops, uint32_t port, bool *hotplug);
/* Checks a mode for a port and the desktop; GPU_OUTPUT_OK or why not */
uint32_t gpu_output_check(const gpu_output_t *output, uint32_t link_khz, gpu_dpll_t *dpll, gpu_fdi_t *fdi);
/* Starts pipe B, FDI B, transcoder B and the port, all but the plane (the kernel shows the
   desktop on it: igd_mirror); on a failure everything started is stopped again */
uint32_t gpu_output_enable(const gpu_ops_t *ops, const gpu_output_t *output, gpu_output_state_t *state);
void gpu_output_disable(const gpu_ops_t *ops, gpu_output_state_t *state);
/* The firmware's monitor on pipe A as an output to start again (false when it is not one) */
bool gpu_output_of_pipe_a(const gpu_ops_t *ops, uint32_t port, gpu_output_t *out);
/* The panel's power (LVDS) through the panel power sequencer: off while only the external
   display shows the desktop */
bool gpu_panel_power(const gpu_ops_t *ops, bool on);
bool gpu_panel_powered(const gpu_ops_t *ops);

char *gpu_hex(char *out, uint32_t value, unsigned digits);
char *gpu_number(char *out, uint32_t value);
char *gpu_text(char *out, const char *text);
char *gpu_edid_line(char *out, const char *bus, const gpu_edid_t *edid);

#endif
