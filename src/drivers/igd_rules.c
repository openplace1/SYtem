#include "igd.h"

/* Which Intel graphics chips GPU.DRV drives and which of their registers it may write;
   apart from igd.c so tools/tests/test_gpu.c checks the rules on the host. */

/* Register windows of Ironlake a display driver may write: [first, last] */
static const uint32_t writable[][2] = {
    {0x45100u, 0x45120u}, /* display watermarks: WM0 of pipes A and B, the low-power ones */
    {0x48250u, 0x48254u}, /* BLC_PWM_CPU_CTL2, BLC_PWM_CPU_CTL: the backlight of the CPU side */
    {0x60000u, 0x61FFFu}, /* pipe A and B timings, data/link M/N, FDI TX */
    {0x68000u, 0x68FFFu}, /* panel fitters */
    {0x70000u, 0x71FFFu}, /* pipe configuration and status, planes, cursors */
    {0xC200Cu, 0xC2010u}, /* FDI_RX_CHICKEN of A and B: FDI's clock pointer (Ironlake's training) */
    {0xC5100u, 0xC5124u}, /* GMBUS0 to GMBUS5 */
    {0xC6000u, 0xC7FFFu}, /* PCH display PLLs, their selection, panel power sequencing */
    {0xC8250u, 0xC8254u}, /* BLC_PWM_PCH_CTL1, CTL2 */
    {0xE0000u, 0xE1FFFu}, /* PCH transcoders A and B, ADPA (VGA), HDMI B to D, LVDS */
    {0xF0000u, 0xF1FFFu}, /* PCH transcoder configuration, FDI RX */
};

bool igd_supported(uint16_t vendor, uint16_t device)
{
    return vendor == 0x8086u && (device == 0x0042u || device == 0x0046u);
}

bool igd_writable(uint32_t reg)
{
    if (reg % 4u)
        return false;
    for (unsigned i = 0; i < sizeof(writable) / sizeof(writable[0]); ++i)
        if (reg >= writable[i][0] && reg <= writable[i][1])
            return true;
    return false;
}

