#ifndef SYBOOT_EFI_H
#define SYBOOT_EFI_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The parts of UEFI (specification 2.x) SYboot uses, written from the specification: tables are
   rows of function pointers in the order it lists them, and every function uses the Microsoft
   x64 calling convention (EFIAPI). */

#define EFIAPI __attribute__((ms_abi))

typedef uint64_t efi_status_t;
typedef void *efi_handle_t;
typedef uint16_t char16_t_;

#define EFI_SUCCESS 0u
#define EFI_ERROR_BIT (1ull << 63)
#define EFI_LOAD_ERROR (EFI_ERROR_BIT | 1u)
#define EFI_INVALID_PARAMETER (EFI_ERROR_BIT | 2u)
#define EFI_UNSUPPORTED (EFI_ERROR_BIT | 3u)
#define EFI_BUFFER_TOO_SMALL (EFI_ERROR_BIT | 5u)
#define EFI_NOT_FOUND (EFI_ERROR_BIT | 14u)
#define EFI_ERROR(status) (((status) & EFI_ERROR_BIT) != 0)

typedef struct
{
    uint32_t data1;
    uint16_t data2, data3;
    uint8_t data4[8];
} efi_guid_t;

typedef struct
{
    uint64_t signature;
    uint32_t revision, header_size, crc32, reserved;
} efi_table_header_t;

typedef struct
{
    uint16_t scan_code;
    uint16_t unicode_char;
} efi_input_key_t;

typedef struct efi_text_input
{
    efi_status_t(EFIAPI *reset)(struct efi_text_input *self, bool extended);
    efi_status_t(EFIAPI *read_key_stroke)(struct efi_text_input *self, efi_input_key_t *key);
    void *wait_for_key;
} efi_text_input_t;

typedef struct efi_text_output
{
    efi_status_t(EFIAPI *reset)(struct efi_text_output *self, bool extended);
    efi_status_t(EFIAPI *output_string)(struct efi_text_output *self, const uint16_t *text);
    void *test_string, *query_mode, *set_mode;
    efi_status_t(EFIAPI *set_attribute)(struct efi_text_output *self, uint64_t attribute);
    efi_status_t(EFIAPI *clear_screen)(struct efi_text_output *self);
    void *set_cursor_position, *enable_cursor, *mode;
} efi_text_output_t;

/* Memory types and allocation kinds */
enum
{
    EFI_RESERVED_MEMORY,
    EFI_LOADER_CODE,
    EFI_LOADER_DATA,
    EFI_BOOT_SERVICES_CODE,
    EFI_BOOT_SERVICES_DATA,
    EFI_RUNTIME_SERVICES_CODE,
    EFI_RUNTIME_SERVICES_DATA,
    EFI_CONVENTIONAL_MEMORY,
    EFI_UNUSABLE_MEMORY,
    EFI_ACPI_RECLAIM_MEMORY,
    EFI_ACPI_MEMORY_NVS,
    EFI_MEMORY_MAPPED_IO,
    EFI_MEMORY_MAPPED_IO_PORT_SPACE,
    EFI_PAL_CODE,
    EFI_PERSISTENT_MEMORY,
};
enum
{
    EFI_ALLOCATE_ANY_PAGES,
    EFI_ALLOCATE_MAX_ADDRESS,
    EFI_ALLOCATE_ADDRESS,
};

typedef struct
{
    uint32_t type;
    uint32_t pad;
    uint64_t physical_start, virtual_start, pages, attribute;
} efi_memory_descriptor_t;

typedef struct
{
    efi_table_header_t header;
    void *raise_tpl, *restore_tpl;
    efi_status_t(EFIAPI *allocate_pages)(uint32_t kind, uint32_t memory_type, uint64_t pages, uint64_t *address);
    efi_status_t(EFIAPI *free_pages)(uint64_t address, uint64_t pages);
    efi_status_t(EFIAPI *get_memory_map)(uint64_t *size, efi_memory_descriptor_t *map, uint64_t *key,
                                         uint64_t *descriptor_size, uint32_t *descriptor_version);
    efi_status_t(EFIAPI *allocate_pool)(uint32_t memory_type, uint64_t size, void **buffer);
    efi_status_t(EFIAPI *free_pool)(void *buffer);
    void *create_event, *set_timer;
    efi_status_t(EFIAPI *wait_for_event)(uint64_t count, void **events, uint64_t *index);
    void *signal_event, *close_event, *check_event;
    void *install_protocol_interface, *reinstall_protocol_interface, *uninstall_protocol_interface;
    efi_status_t(EFIAPI *handle_protocol)(efi_handle_t handle, const efi_guid_t *protocol, void **interface);
    void *reserved, *register_protocol_notify, *locate_handle, *locate_device_path, *install_configuration_table;
    void *load_image, *start_image, *exit, *unload_image;
    efi_status_t(EFIAPI *exit_boot_services)(efi_handle_t image, uint64_t map_key);
    void *get_next_monotonic_count;
    efi_status_t(EFIAPI *stall)(uint64_t microseconds);
    efi_status_t(EFIAPI *set_watchdog_timer)(uint64_t seconds, uint64_t code, uint64_t size, const uint16_t *data);
    void *connect_controller, *disconnect_controller, *open_protocol, *close_protocol, *open_protocol_information;
    void *protocols_per_handle, *locate_handle_buffer;
    efi_status_t(EFIAPI *locate_protocol)(const efi_guid_t *protocol, void *registration, void **interface);
} efi_boot_services_t;

typedef struct
{
    efi_guid_t guid;
    void *table;
} efi_configuration_table_t;

typedef struct
{
    efi_table_header_t header;
    uint16_t *firmware_vendor;
    uint32_t firmware_revision;
    efi_handle_t console_in_handle;
    efi_text_input_t *con_in;
    efi_handle_t console_out_handle;
    efi_text_output_t *con_out;
    efi_handle_t standard_error_handle;
    efi_text_output_t *std_err;
    void *runtime_services;
    efi_boot_services_t *boot_services;
    uint64_t table_entries;
    efi_configuration_table_t *configuration_table;
} efi_system_table_t;

typedef struct
{
    uint32_t revision;
    efi_handle_t parent;
    efi_system_table_t *system_table;
    efi_handle_t device;
    void *file_path, *reserved;
    uint32_t load_options_size;
    void *load_options;
    void *image_base;
    uint64_t image_size;
    uint32_t code_type, data_type;
    void *unload;
} efi_loaded_image_t;

typedef struct efi_file
{
    uint64_t revision;
    efi_status_t(EFIAPI *open)(struct efi_file *self, struct efi_file **out, const uint16_t *name, uint64_t mode,
                               uint64_t attributes);
    efi_status_t(EFIAPI *close)(struct efi_file *self);
    void *delete_;
    efi_status_t(EFIAPI *read)(struct efi_file *self, uint64_t *size, void *buffer);
    void *write, *get_position;
    efi_status_t(EFIAPI *set_position)(struct efi_file *self, uint64_t position);
    efi_status_t(EFIAPI *get_info)(struct efi_file *self, const efi_guid_t *type, uint64_t *size, void *buffer);
} efi_file_t;

#define EFI_FILE_MODE_READ 1u

typedef struct
{
    uint64_t size, file_size, physical_size;
    uint8_t times[48];
    uint64_t attribute;
    uint16_t name[];
} efi_file_info_t;

typedef struct efi_simple_file_system
{
    uint64_t revision;
    efi_status_t(EFIAPI *open_volume)(struct efi_simple_file_system *self, efi_file_t **root);
} efi_simple_file_system_t;

typedef struct
{
    uint32_t version, width, height, pixel_format;
    uint32_t red_mask, green_mask, blue_mask, reserved_mask;
    uint32_t pixels_per_scan_line;
} efi_gop_mode_info_t;

enum
{
    EFI_PIXEL_RGB_RESERVED,
    EFI_PIXEL_BGR_RESERVED,
    EFI_PIXEL_BIT_MASK,
    EFI_PIXEL_BLT_ONLY,
};

typedef struct
{
    uint32_t max_mode, mode;
    efi_gop_mode_info_t *info;
    uint64_t size_of_info;
    uint64_t frame_buffer_base, frame_buffer_size;
} efi_gop_mode_t;

typedef struct efi_gop
{
    efi_status_t(EFIAPI *query_mode)(struct efi_gop *self, uint32_t mode, uint64_t *size, efi_gop_mode_info_t **info);
    efi_status_t(EFIAPI *set_mode)(struct efi_gop *self, uint32_t mode);
    void *blt;
    efi_gop_mode_t *mode;
} efi_gop_t;

#define EFI_LOADED_IMAGE_GUID {0x5B1B31A1, 0x9562, 0x11D2, {0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B}}
#define EFI_SIMPLE_FILE_SYSTEM_GUID {0x964E5B22, 0x6459, 0x11D2, {0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B}}
#define EFI_FILE_INFO_GUID {0x09576E92, 0x6D3F, 0x11D2, {0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B}}
#define EFI_GOP_GUID {0x9042A9DE, 0x23DC, 0x4A38, {0x96, 0xFB, 0x7A, 0xDE, 0xD0, 0x80, 0x51, 0x6A}}

#endif
