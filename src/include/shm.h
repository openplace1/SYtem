#ifndef SYTEM_SHM_H
#define SYTEM_SHM_H
#include "process.h"
#include <stdint.h>

/* Shared memory: pages a process creates and one named peer may map as well, e.g. a window
   surface the compositor reads. The pages live until the last mapping is gone. Mappings lie
   between SHM_BASE and SHM_LIMIT, each followed by an unmapped guard page. */
#define SHM_BASE 0x40000000u
#define SHM_LIMIT 0xBF000000u
#define SHM_MAX_SIZE (16u * 1024u * 1024u)
#define SHM_MAPPING_LIMIT 256u
/* The peer of an object every process may map, read only: only /GUI/Core and system programs
   create one, e.g. the compositor's glyphs. Others cannot pass its pages to system calls. */
#define SHM_PUBLIC 0xFFFFFFFFu

/* Each returns the object id or a negative PROCESS_* error; *address is the caller's mapping.
   shm_map also tells the size in bytes, so a peer never reads past the pages it got. */
int32_t shm_create(uint32_t size, uint32_t peer, uint32_t *address);
int32_t shm_map(uint32_t id, uint32_t *address, uint32_t *size);
int32_t shm_unmap(uint32_t id);
/* The caller's mapping of an object and its size in bytes; 0 when it has none. */
uint32_t shm_address(uint32_t id, uint32_t *size);
void shm_release(process_t *process);
/* True when the range lies inside one shared memory mapping of the process, so system calls
   may read and write it like the program window. */
bool shm_covers(const process_t *process, uint32_t address, uint32_t size);
/* The frames of shared memory id for the GPU (gpu_draw.h): only when process has it mapped,
   and with write only when it may write it (not a public one of another process). */
bool shm_gpu_frames(void *process, uint32_t id, bool write, const uint32_t **frames, uint32_t *pages); /* igd_frames_fn */

#endif
