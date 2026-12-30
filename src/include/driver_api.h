#ifndef SYTEM_DRIVER_API_H
#define SYTEM_DRIVER_API_H
#include <stdint.h>

/*
 * Drivers (API version 11) are Ring 3 programs in /Drivers that /Drivers/DRIVERS.CFG names.
 * The file gives each one its I/O ports, interrupts and role; the kernel opens only those
 * ports for it, sends its interrupts as KERNEL_MSG_IRQ messages and starts it again when it
 * stops on a fault. A driver cannot reach kernel memory or other hardware. A PCI card that
 * does DMA (PCI=VVVV:DDDD) brings its own interrupt and is reached only through
 * driver_device, because the kernel keeps the memory the card writes to.
 */

#define DRIVER_NAME_CAPACITY 16u
#define DRIVER_PATH_CAPACITY 64u
#define DRIVER_ARGS_CAPACITY 64u
#define DRIVER_PORT_RANGES 8u

/* What a driver may hand the kernel; the kernel uses its own code while none runs. */
enum
{
    DRIVER_ROLE_NONE,
    DRIVER_ROLE_CLOCK, /* the real-time clock: publishes the time (DRIVER_PUBLISH_CLOCK) */
    DRIVER_ROLE_INPUT, /* the keyboard and the mouse: port 60, IRQ 1 and 12, driver_device */
    DRIVER_ROLE_NETWORK, /* a network card on PCI; programs talk to it with net_api.h messages */
    DRIVER_ROLE_CD,      /* CD drives: reads discs for the /CD folder (cd requests below) */
    DRIVER_ROLE_USB,     /* the USB controllers (UHCI); may also publish keys and the mouse */
    DRIVER_ROLE_SOUND,   /* an AC'97 sound card on PCI; programs talk to it with sound_api.h
                            messages */
    DRIVER_ROLE_DISPLAY  /* the graphics chip on PCI (Intel Ironlake, igd.h): display registers,
                            EDID and the backlight; programs talk to it with gpu_api.h */
};

enum
{
    DRIVER_STOPPED,
    DRIVER_RUNNING,
    DRIVER_RESTARTING, /* stopped on a fault; starts again in a moment */
    DRIVER_FAILED      /* kept failing, or could not start */
};

/* driver_control actions; they need the driver command typed at the system shell prompt or
   the driver manager, /GUI/Apps/Drivers.bin. AUTOSTART and MANUAL also change the driver's
   line in DRIVERS.CFG, so the choice stays for the next boot. */
enum
{
    DRIVER_START = 1,
    DRIVER_STOP,
    DRIVER_RESTART,
    DRIVER_AUTOSTART, /* starts with the system */
    DRIVER_MANUAL,    /* starts only when asked */
    /* name is the ID of a driver in the store's repository, /Store/Drivers/ID (its DRIVER.CFG:
       VERSION=, FILE=NAME.DRV and one or more LINE= of DRIVERS.CFG): INSTALL copies the file
       to /Drivers, writes the lines (an update replaces them) and starts the drivers; REMOVE
       stops them and takes the lines and the file away. /Drivers/STORE.CFG records them as
       ID=VERSION FILE NAME,NAME. The keyboard, clock, CD and USB drivers are the system's. */
    DRIVER_INSTALL,
    DRIVER_REMOVE
};

/* driver_publish kinds */
enum
{
    DRIVER_PUBLISH_CLOCK = 1, /* rtc_time_t: the time the clock chip shows now */
    DRIVER_PUBLISH_KEYS,      /* 1 to 64 bytes of keyboard scan codes (set 1); INPUT only */
    DRIVER_PUBLISH_MOUSE,     /* driver_mouse_t; INPUT only */
    DRIVER_PUBLISH_CD,        /* driver_cd_answer_t and its data: the answer to KERNEL_MSG_CD */
    DRIVER_PUBLISH_USB        /* up to DRIVER_USB_DEVICE_LIMIT driver_usb_device_t: the devices
                                 attached now, for device_info; USB only */
};

#define DRIVER_KEYS_LIMIT 64u
#define DRIVER_MOUSE_ABSOLUTE 1u
#define DRIVER_MOUSE_SCALE 65536u /* absolute positions run from 0 to 65535 across the screen */
#define DRIVER_MOUSE_STEP 1024    /* largest relative move in one report */

/* The kernel places the pointer on the screen; the driver does not need to know its size. */
typedef struct
{
    uint32_t flags;   /* DRIVER_MOUSE_ABSOLUTE */
    int32_t x;        /* absolute: 0..65535; relative: movement to the right */
    int32_t y;        /* absolute: 0..65535; relative: movement down */
    uint32_t buttons; /* MOUSE_LEFT, MOUSE_RIGHT, MOUSE_MIDDLE (input.h) */
    int32_t wheel;    /* positive scrolls down, -127..127 */
} driver_mouse_t;

/* driver_device requests: hardware the kernel keeps, used on a driver's behalf. Each takes
   two arguments and fills result[0..3]. The INPUT role may use the first three, the NETWORK
   role the NIC requests, the SOUND role the SOUND requests. */
enum
{
    DRIVER_DEVICE_PS2_STATUS = 1, /* result[0]: status of the keyboard controller (ps2.h) */
    DRIVER_DEVICE_PS2_COMMAND,    /* a: one of the controller commands ps2.h allows */
    DRIVER_DEVICE_VMMOUSE,        /* a: VMWARE_GET_VERSION or a VMMOUSE_* command, b: its argument;
                                     result: EAX to EDX */
    DRIVER_DEVICE_NIC_INFO,       /* result[0]: vendor << 16 | device, result[1]: IRQ */
    DRIVER_DEVICE_NIC_READ,       /* a: register (e1000.h); result[0]: its value */
    DRIVER_DEVICE_NIC_WRITE,      /* a: register, b: value; the kernel keeps the DMA registers */
    DRIVER_DEVICE_NIC_SEND,       /* a: an Ethernet frame without its checksum, b: its length;
                                     PROCESS_BUSY while the card has no free buffer */
    DRIVER_DEVICE_NIC_RECEIVE,    /* a: buffer of at least DRIVER_FRAME_LIMIT bytes, b: its size;
                                     result[0]: length of the next frame, 0 when none waits;
                                     result[1]: frames dropped for errors */
    DRIVER_DEVICE_CD_INFO,        /* result[0]: bit n for each ATAPI drive n (0 primary master,
                                     1 primary slave, 2 and 3 secondary) */
    DRIVER_DEVICE_CD_PACKET,      /* a: driver_cd_packet_t; result[0]: bytes read; result[1]: 0,
                                     or the drive's error register | 0x100 when it reported an
                                     error (sense key in bits 4 to 7; REQUEST SENSE tells more) */
    DRIVER_DEVICE_USB_INFO,       /* result[0]: root ports: two on each UHCI controller, then
                                     those of the xHCI controllers, then those of EHCI */
    DRIVER_DEVICE_USB_PORT,       /* a: root port, b: DRIVER_USB_PORT_*; result[0]: its
                                     DRIVER_USB_STATUS_* bits after the action, result[1]: its
                                     bus (controller), result[2]: its number there, from 1 */
    DRIVER_DEVICE_USB_CONTROL,    /* a: driver_usb_control_t; result[0]: bytes of the data stage,
                                     result[1]: 0 or DRIVER_USB_ERROR_* */
    DRIVER_DEVICE_USB_PIPE_OPEN,  /* a: driver_usb_pipe_t, an interrupt IN endpoint the kernel
                                     polls every frame; result[0]: the pipe */
    DRIVER_DEVICE_USB_PIPE_READ,  /* a: pipe, b: buffer of 64 bytes; result[0]: bytes of the next
                                     report, 0 while none came; result[1]: 0 or DRIVER_USB_ERROR_* */
    DRIVER_DEVICE_USB_PIPE_CLOSE, /* a: pipe */
    DRIVER_DEVICE_SOUND_INFO,     /* result[0]: vendor << 16 | device, result[1]: IRQ,
                                     result[2]: descriptors, result[3]: bytes in each buffer
                                     (ac97.h: AC97_DESCRIPTORS, AC97_PERIOD_BYTES) */
    DRIVER_DEVICE_SOUND_MIXER_READ,  /* a: codec register (ac97.h); result[0]: its value */
    DRIVER_DEVICE_SOUND_MIXER_WRITE, /* a: codec register, b: 16-bit value */
    DRIVER_DEVICE_SOUND_READ,     /* a: bus master register; result[0]: its value */
    DRIVER_DEVICE_SOUND_WRITE,    /* a: bus master register, b: value; the kernel keeps the
                                     descriptor lists, the box reset and the recording boxes */
    DRIVER_DEVICE_SOUND_RESET,    /* stops the PCM output and starts it over at descriptor 0 */
    DRIVER_DEVICE_SOUND_FILL,     /* a: descriptor, b: AC97_PERIOD_BYTES of 16-bit stereo samples
                                     at 48 kHz for its buffer */
    /* USB again: what an xHCI controller must know besides the transfers. UHCI accepts them
       and has nothing to do. */
    DRIVER_DEVICE_USB_ATTACH,     /* a: driver_usb_attach_t: a new device that answers at address
                                     0 until SET_ADDRESS gives it its own (xHCI addresses it
                                     itself; the kernel keeps the address the driver chose) */
    DRIVER_DEVICE_USB_DETACH,     /* a: bus, b: address; the device is gone */
    DRIVER_DEVICE_USB_HUB,        /* a: bus, b: address | ports << 8 | think time << 16 */
    DRIVER_DEVICE_USB_BULK,       /* a: driver_usb_bulk_t; result[0]: bytes moved, result[1]: 0
                                     or DRIVER_USB_ERROR_*; not for low-speed devices */
    DRIVER_DEVICE_USB_STORAGE,    /* a: driver_usb_storage_t: a configured mass storage device
                                     (bulk-only, SCSI); the kernel makes it a disk and mounts its
                                     volumes. result[0]: the disk number, result[1]: the letter of
                                     its first volume or 0, result[2]: 512-byte sectors (DETACH
                                     takes the disk away again) */
    /* The DISPLAY role (igd.h) */
    DRIVER_DEVICE_GPU_INFO,       /* a: page (igd_info) */
    DRIVER_DEVICE_GPU_READ,       /* a: register; result[0]: its value */
    DRIVER_DEVICE_GPU_WRITE,      /* a: register, b: value; display registers only */
    DRIVER_DEVICE_GPU_RESIZE,     /* a: width << 16 | height, b: pitch: the firmware's framebuffer
                                     now shows that much (the driver changed the plane); the
                                     desktop opens the display again */
    DRIVER_DEVICE_GPU_FLIP,       /* a: 1 allows page flipping with three buffers in graphics
                                     memory (the kernel checks the GTT and starts it with the
                                     desktop; the system log says how it went), 3 also the 2D
                                     acceleration (igd.h, gpu_ring.h), 7 also the 3D pipeline
                                     (gpu_3d.h), 0 stops all */
    DRIVER_DEVICE_GPU_CLOCK,      /* a: 0 AUTO, 1 FAST, 2 BIOS (gpu_clock.h, igd_gpu_clock): how
                                     the GPU's clock starts, and every half second the tick
                                     that slows an idle GPU; b: 1 RC6 on (igd_gpu_rc6) */
    DRIVER_DEVICE_GPU_MIRROR,     /* a: 1 plane B shows the desktop of plane A and follows its
                                     page flips (pipe B runs: the driver started it), 0 plane B
                                     off (igd_mirror) */
    DRIVER_DEVICE_GPU_EXTEND,     /* a: 1 the extended desktop with the monitor right of the panel,
                                     2 left of it, 3 only the monitor (gpu_extend.h EXTEND_* + 1),
                                     with the monitor's b: width << 16 | height (pipe B runs in that
                                     mode), 0 off (igd_extend); needs a desktop session */
    DRIVER_DEVICE_GPU_HANG_TEST,  /* hangs the render engine on purpose, to try recovery (igd.h) */
    DRIVER_DEVICE_GPU_RECOVER     /* a: 1 recovery after a hang on (RECOVER=ON), 0 off; at once,
                                     not only at the next start (igd_gpu_recover) */
};

/* USB: the kernel keeps the controllers' frame lists, queue heads, transfer descriptors and
   buffers, so a driver never gives a controller an address. */
enum
{
    DRIVER_USB_PORT_STATUS,
    DRIVER_USB_PORT_RESET,   /* resets the device and enables the port */
    DRIVER_USB_PORT_DISABLE,
    DRIVER_USB_PORT_CLEAR    /* forgets the change bits */
};

#define DRIVER_USB_STATUS_CONNECTED 0x01u
#define DRIVER_USB_STATUS_ENABLED 0x02u
#define DRIVER_USB_STATUS_LOW_SPEED 0x04u
#define DRIVER_USB_STATUS_CHANGED 0x08u /* connected or disconnected since the last CLEAR */
#define DRIVER_USB_STATUS_HIGH_SPEED 0x10u
#define DRIVER_USB_STATUS_SUPER_SPEED 0x20u

#define DRIVER_USB_ERROR_STALL 1u
#define DRIVER_USB_ERROR_TIMEOUT 2u
#define DRIVER_USB_ERROR_OTHER 3u

#define DRIVER_USB_LOW_SPEED 0x01u   /* flags: a low-speed device, also behind a hub */
#define DRIVER_USB_HIGH_SPEED 0x02u  /* none of the three: full speed */
#define DRIVER_USB_SUPER_SPEED 0x04u
#define DRIVER_USB_BUSES 12u         /* UHCI controllers are buses 0-3, xHCI 4-7, EHCI 8-11 */
#define DRIVER_USB_BULK_LIMIT 65536u
#define DRIVER_USB_CONTROL_LIMIT 1024u /* bytes in the data stage of one control transfer */
#define DRIVER_USB_PIPES 8u          /* interrupt pipes on each controller */
#define DRIVER_USB_REPORT_LIMIT 64u

typedef struct
{
    uint8_t bus;        /* controller */
    uint8_t address;    /* 0 to 127 */
    uint8_t endpoint;   /* 0 for the default pipe */
    uint8_t flags;      /* DRIVER_USB_LOW_SPEED */
    uint16_t max_packet; /* of the endpoint: 8, 16, 32 or 64 */
    uint16_t length;    /* bytes of the data stage, up to DRIVER_USB_CONTROL_LIMIT */
    uint8_t setup[8];   /* the request; bit 7 of the first byte: data from the device */
    uint32_t buffer;    /* the data stage in the driver's memory */
} driver_usb_control_t;

typedef struct
{
    uint8_t bus;
    uint8_t address;
    uint8_t endpoint; /* without the direction bit */
    uint8_t flags;
    uint16_t max_packet; /* up to DRIVER_USB_REPORT_LIMIT */
    uint8_t interval;    /* bInterval of the endpoint */
    uint8_t reserved;
} driver_usb_pipe_t;

typedef struct
{
    uint8_t bus;
    uint8_t root_port;   /* number on its bus, from 1 */
    uint8_t flags;       /* speed: DRIVER_USB_LOW_SPEED, _HIGH_SPEED or _SUPER_SPEED */
    uint8_t hub_address; /* the hub it hangs on, 0 on a root port */
    uint8_t hub_port;
    uint8_t reserved[3];
    uint32_t route;      /* hub ports from the root, four bits each, the first in bits 0-3 */
} driver_usb_attach_t;

typedef struct
{
    uint8_t bus;
    uint8_t address;
    uint8_t endpoint;    /* with the direction bit 0x80 for IN */
    uint8_t flags;
    uint16_t max_packet;
    uint16_t reserved;
    uint32_t length;     /* up to DRIVER_USB_BULK_LIMIT */
    uint32_t buffer;     /* in the driver's memory */
} driver_usb_bulk_t;

typedef struct driver_usb_storage
{
    uint8_t bus;
    uint8_t address;
    uint8_t interface;
    uint8_t endpoint_in;  /* bulk endpoints, without the direction bit */
    uint8_t endpoint_out;
    uint8_t flags;
    uint16_t reserved;
    uint16_t max_in;
    uint16_t max_out;
} driver_usb_storage_t;

#define DRIVER_USB_DEVICE_LIMIT 16u

typedef struct
{
    uint16_t vendor;
    uint16_t product;
    uint32_t class_code; /* class << 16 | subclass << 8 | protocol, of the device or the interface */
    uint8_t bus;
    uint8_t port;        /* root port, 1-based */
    uint8_t address;
    uint8_t hub_port;    /* port of the hub it hangs on, 0 on a root port */
    char name[32];
} driver_usb_device_t;

/* The kernel sends only packets that read: TEST UNIT READY, REQUEST SENSE, INQUIRY, START STOP
   UNIT (also opens the tray), PREVENT ALLOW MEDIUM REMOVAL, READ CAPACITY, READ(10), READ TOC,
   GET EVENT STATUS NOTIFICATION, READ DISC INFORMATION and MODE SENSE(10). */
typedef struct
{
    uint8_t packet[12];
    uint32_t drive;  /* 0 to 3, a bit of DRIVER_DEVICE_CD_INFO */
    uint32_t buffer; /* where the answer goes in the driver's memory */
    uint32_t size;   /* up to DRIVER_CD_DATA_LIMIT */
} driver_cd_packet_t;

/* Requests for the /CD folder. The kernel sends one at a time as KERNEL_MSG_CD with the path
   inside the disc ("/" is its root); the driver answers with DRIVER_PUBLISH_CD. */
enum
{
    DRIVER_CD_STAT = 1, /* answer: one fat32_entry_t */
    DRIVER_CD_LIST,     /* skip the first offset entries, then up to capacity fat32_entry_t */
    DRIVER_CD_READ,     /* capacity bytes from offset; fewer at the end of the file */
    DRIVER_CD_STAT_LONG, /* answer: one fs_entry_t with the long (Joliet) name and its alias */
    DRIVER_CD_LIST_LONG  /* as DRIVER_CD_LIST, with fs_entry_t */
};

#define DRIVER_CD_DATA_LIMIT 65536u
#define DRIVER_CD_PATH_CAPACITY 1024u /* FS_PATH_CAPACITY */

typedef struct
{
    uint32_t type; /* KERNEL_MSG_CD */
    uint32_t request;
    uint32_t offset;
    uint32_t capacity;
    char path[DRIVER_CD_PATH_CAPACITY];
} kernel_cd_t;

typedef struct
{
    uint32_t result; /* a fat32_result_t: FAT32_OK, FAT32_NOT_FOUND, FAT32_IO_ERROR ... */
    uint32_t count;  /* entries or bytes that follow */
} driver_cd_answer_t;

#define DRIVER_FRAME_MINIMUM 14u /* addresses and type */
#define DRIVER_FRAME_LIMIT 1518u

typedef struct
{
    char name[DRIVER_NAME_CAPACITY];
    char path[DRIVER_PATH_CAPACITY];
    char args[DRIVER_ARGS_CAPACITY];
    uint32_t pid;   /* 0 while it does not run */
    uint32_t state; /* DRIVER_STOPPED ... */
    uint32_t role;
    uint32_t irqs; /* bit n: IRQ n */
    uint32_t port_ranges;
    uint16_t ports[DRIVER_PORT_RANGES][2]; /* first and last port of each range */
    uint32_t interrupts; /* delivered since boot */
    uint32_t restarts;   /* automatic restarts since it was started */
    uint32_t manual;     /* starts only with the driver command */
    uint32_t end_reason; /* PROCESS_END_* of its last run */
    uint32_t end_vector;
    uint32_t end_address;
    int32_t end_code;
    /* Added with network cards: programs built before get the structure without them. */
    uint16_t pci_vendor; /* PCI=VVVV:DDDD, 0 without */
    uint16_t pci_device;
} driver_info_t;

#define DRIVER_INFO_FIRST_SIZE __builtin_offsetof(driver_info_t, pci_vendor)

/* Devices the system knows, for device_info: the cards on PCI and the drives. */
enum
{
    DEVICE_PCI = 1,
    DEVICE_DISK, /* an ATA disk the kernel drives */
    DEVICE_CD,   /* an ATAPI drive */
    DEVICE_USB   /* reported by the USB driver */
};

#define DEVICE_NAME_CAPACITY 48u

typedef struct
{
    uint32_t kind;   /* DEVICE_PCI ... */
    uint16_t vendor; /* PCI and USB */
    uint16_t device;
    uint32_t class_code; /* PCI: class, subclass and interface; USB: class, subclass, protocol */
    uint8_t bus;         /* PCI: bus, slot, function; drives: channel, 0 or 1 for the drive;
                            USB: controller, root port (1-based), address */
    uint8_t slot;
    uint8_t function;
    uint8_t irq;      /* 0xFF without */
    uint32_t sectors; /* drives: size in 512-byte sectors, 0 for a CD without a disc; USB: the
                         port of the hub the device hangs on, 0 on a root port */
    char name[DEVICE_NAME_CAPACITY];   /* drives: the model */
    char driver[DRIVER_NAME_CAPACITY]; /* the driver of DRIVERS.CFG that serves it, or "" */
} device_info_t;

#endif
