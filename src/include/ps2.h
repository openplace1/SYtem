#ifndef SYTEM_PS2_H
#define SYTEM_PS2_H

/* The PS/2 keyboard controller (8042) and the VMware mouse port, shared by the kernel's own
   input code and the input driver /Drivers/PS2.DRV. */

#define PS2_DATA 0x60u
#define PS2_CONTROL 0x64u /* status when read, a controller command when written */

/* Status bits */
#define PS2_OUTPUT_FULL 0x01u /* a byte waits at PS2_DATA */
#define PS2_INPUT_FULL 0x02u  /* the controller has not taken the last byte yet */
#define PS2_FROM_MOUSE 0x20u  /* the waiting byte comes from the mouse */

/* Controller commands an input driver may send (driver_device); the others, such as 0xD1
   (output port) and 0xF0-0xFF (pulse lines), can reset the computer. */
#define PS2_READ_CONFIG 0x20u
#define PS2_WRITE_CONFIG 0x60u
#define PS2_MOUSE_OFF 0xA7u
#define PS2_MOUSE_ON 0xA8u
#define PS2_KEYBOARD_OFF 0xADu
#define PS2_KEYBOARD_ON 0xAEu
#define PS2_TO_MOUSE 0xD4u /* the next byte at PS2_DATA goes to the mouse */

/* Configuration byte */
#define PS2_CONFIG_KEYBOARD_IRQ 0x01u
#define PS2_CONFIG_MOUSE_IRQ 0x02u
#define PS2_CONFIG_KEYBOARD_CLOCK_OFF 0x10u
#define PS2_CONFIG_MOUSE_CLOCK_OFF 0x20u

/* Mouse commands and its answer */
#define PS2_MOUSE_DEFAULTS 0xF6u
#define PS2_MOUSE_STREAM 0xF4u
#define PS2_MOUSE_QUIET 0xF5u
#define PS2_ACK 0xFAu

/* QEMU and VMware report an absolute pointer through the VMware port: the magic number in
   EAX, an argument in EBX and the command in ECX; answers come back in EAX to EDX. */
#define VMWARE_PORT 0x5658u
#define VMWARE_MAGIC 0x564D5868u
#define VMWARE_GET_VERSION 10u
#define VMMOUSE_DATA 39u    /* argument: how many words to read, 1 to 4 */
#define VMMOUSE_STATUS 40u  /* EAX: words waiting in the low half, 0xFFFF in the high half on errors */
#define VMMOUSE_COMMAND 41u /* argument: one of the four below */
#define VMMOUSE_READ_ID 0x45414552u
#define VMMOUSE_DISABLE 0x000000F5u
#define VMMOUSE_REQUEST_RELATIVE 0x4C455252u
#define VMMOUSE_REQUEST_ABSOLUTE 0x53424152u
#define VMMOUSE_VERSION 0x3442554Au
/* First word of each event */
#define VMMOUSE_LEFT 0x20u
#define VMMOUSE_RIGHT 0x10u
#define VMMOUSE_MIDDLE 0x08u

#endif
