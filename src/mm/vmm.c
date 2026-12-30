#include "vmm.h"
#include "smp.h"
#include "pmm.h"

/* Four levels: PML4, page directory pointer table (1 GiB an entry), page directory (2 MiB an
   entry), page table (4 KiB). The kernel parts lie in the first 4 GiB: the first 4 MiB one to
   one (two 2 MiB pages in each address space's first page directory) and the last GiB from
   PHYSMAP_BASE, whose page directory all address spaces share: physical memory in 2 MiB pages
   and the device window in page tables of its own. Only kernel code and program code are
   executable: data, physical memory and devices carry the NX bit. */

#define PAGE_LARGE 0x080u
#define PAGE_UNCACHED 0x018u /* PWT and PCD */
#define ADDRESS_MASK 0x000FFFFFFFFFF000ull
#define KERNEL_GIB 3u                                       /* PDPT entry of 0xC0000000 */
#define DEVICE_FIRST ((DEVICE_BASE - PHYSMAP_BASE) >> 21)   /* page directory entry */
#define DEVICE_TABLES (DEVICE_SIZE >> 21)
#define LOW_ENTRIES 2u                                      /* 2 MiB pages of the first 4 MiB */

typedef uint64_t entry_t;

static entry_t kernel_pml4[512] __attribute__((aligned(4096)));
static entry_t kernel_pdpt[512] __attribute__((aligned(4096)));
static entry_t kernel_low[512] __attribute__((aligned(4096)));
/* Shared by every address space, so a device mapped later appears in all of them. */
static entry_t kernel_high[512] __attribute__((aligned(4096)));
static entry_t device_tables[DEVICE_TABLES][512] __attribute__((aligned(4096)));
/* The first 4 MiB in 4 KiB pages, so kernel code and data get different rights */
static entry_t kernel_pages[LOW_ENTRIES][512] __attribute__((aligned(4096)));

extern uint8_t __text_start[], __text_end[], __rodata_end[];

static bool paging_on;

static uint64_t current_directory(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr3, %0" : "=r"(value));
    return value & ADDRESS_MASK;
}

static void flush(uintptr_t virtual_address)
{
    __asm__ volatile("invlpg (%0)" : : "r"(virtual_address) : "memory");
}

static void clear_page(uint32_t physical)
{
    uint64_t *words = phys_to_virt(physical);
    for (unsigned i = 0; i < 512; ++i)
        words[i] = 0;
}

static uint32_t table_of(entry_t entry)
{
    return (uint32_t)(entry & ADDRESS_MASK);
}

/* Kernel tables lie in the kernel image, which the first 4 MiB map one to one. */
static uint64_t physical_of(const void *table)
{
    return (uint64_t)(uintptr_t)table;
}

bool vmm_ready(void)
{
    return paging_on;
}

static uint64_t nx_bit;
static bool smep_on;
volatile uint8_t vmm_smap;

bool vmm_nx(void)
{
    return nx_bit != 0;
}

bool vmm_smep(void)
{
    return smep_on;
}

static void cpuid(uint32_t leaf, uint32_t out[4])
{
    __asm__ volatile("cpuid" : "=a"(out[0]), "=b"(out[1]), "=c"(out[2]), "=d"(out[3]) : "a"(leaf), "c"(0));
}

/* boot.asm turned on EFER.NXE when the processor has NX; without it bit 63 is reserved. */
static uint64_t read_efer(void)
{
    uint32_t low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(0xC0000080u));
    return (uint64_t)high << 32 | low;
}

/* The first 4 MiB in 4 KiB pages: kernel code read-only and executable, its constants
   read-only, everything else (low memory, data, the stack, free frames) writable and not
   executable. */
static void map_low(void)
{
    uint32_t text = (uint32_t)(uintptr_t)__text_start, text_end = (uint32_t)(uintptr_t)__text_end;
    uint32_t constants_end = (uint32_t)(uintptr_t)__rodata_end;
    for (uint32_t i = 0; i < LOW_ENTRIES * 512u; ++i)
    {
        uint32_t address = i * PAGE_SIZE;
        entry_t entry = address | PAGE_PRESENT;
        if (address < text || address >= text_end)
            entry |= nx_bit;
        if (address < text || address >= constants_end)
            entry |= PAGE_WRITE;
        kernel_pages[i / 512][i % 512] = entry;
    }
    for (uint32_t i = 0; i < LOW_ENTRIES; ++i)
        kernel_low[i] = physical_of(kernel_pages[i]) | PAGE_PRESENT | PAGE_WRITE;
}

static void protect(void)
{
    uint32_t r[4];
    cpuid(0, r);
    bool leaf7 = r[0] >= 7;
    if (leaf7)
        cpuid(7, r);
    uint64_t cr0, cr4;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 1u << 16; /* WP: Ring 0 respects read-only pages too */
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    if (leaf7 && (r[1] & (1u << 7)))
    {
        cr4 |= 1u << 20; /* SMEP */
        smep_on = true;
    }
    if (leaf7 && (r[1] & (1u << 20)))
    {
        __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
        __asm__ volatile("clac" : : : "memory", "cc");
        cr4 |= 1u << 21; /* SMAP */
        vmm_smap = 1;
    }
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
}

/* The end of the kernel's map of physical memory (PHYSMAP_BASE on): the usable memory of the
   memory map in 2 MiB pages, which may stop below firmware tables at the top of RAM */
static uint64_t physmap_top;

uint64_t vmm_physmap_top(void)
{
    return physmap_top;
}

bool vmm_init(uint32_t memory_top)
{
    if (read_efer() & (1u << 11))
        nx_bit = PAGE_NX;
    map_low();
    if (memory_top > PHYSMAP_LIMIT)
        memory_top = PHYSMAP_LIMIT;
    uint32_t pages = (memory_top + 0x1FFFFFu) >> 21;
    physmap_top = (uint64_t)pages << 21;
    for (uint32_t i = 0; i < pages; ++i)
        kernel_high[i] = (uint64_t)i << 21 | PAGE_PRESENT | PAGE_WRITE | PAGE_LARGE | nx_bit;
    for (uint32_t i = 0; i < DEVICE_TABLES; ++i)
        kernel_high[DEVICE_FIRST + i] = physical_of(device_tables[i]) | PAGE_PRESENT | PAGE_WRITE;
    kernel_pdpt[0] = physical_of(kernel_low) | PAGE_PRESENT | PAGE_WRITE;
    kernel_pdpt[KERNEL_GIB] = physical_of(kernel_high) | PAGE_PRESENT | PAGE_WRITE;
    kernel_pml4[0] = physical_of(kernel_pdpt) | PAGE_PRESENT | PAGE_WRITE;
    __asm__ volatile("mov %0, %%cr3" : : "r"(physical_of(kernel_pml4)) : "memory");
    paging_on = true;
    vmm_pat_init();
    protect();
    return true;
}

bool vmm_map_device_high(uint32_t offset, uint64_t physical)
{
    uint32_t eax = 0x80000000u, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    unsigned bits = 36;
    if (eax >= 0x80000008u)
    {
        eax = 0x80000008u;
        __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
        bits = eax & 0xFFu;
    }
    if ((offset != DEVICE_HIGH && offset != DEVICE_HIGH + DEVICE_HIGH_SIZE) || physical & 0x3FFFFFull ||
        physical >> bits || physical < 0x100000000ull)
        return false;
    for (uint32_t page = 0; page < DEVICE_HIGH_SIZE / PAGE_SIZE; ++page)
    {
        uint32_t index = offset / PAGE_SIZE + page;
        device_tables[index / 512][index % 512] =
            (physical + (uint64_t)page * PAGE_SIZE) | PAGE_PRESENT | PAGE_WRITE | PAGE_UNCACHED | nx_bit;
        flush(DEVICE_BASE + index * PAGE_SIZE);
    }
    smp_tlb_changed();
    return true;
}

uint32_t vmm_kernel_directory(void)
{
    return (uint32_t)physical_of(kernel_pml4);
}

/* A PML4 with its first PDPT and first page directory, which holds the low kernel pages */
uint32_t vmm_create(void)
{
    uint32_t pml4 = pmm_alloc();
    uint32_t pdpt = pmm_alloc();
    uint32_t low = pmm_alloc();
    if (!pml4 || !pdpt || !low)
    {
        if (pml4)
            pmm_free(pml4);
        if (pdpt)
            pmm_free(pdpt);
        if (low)
            pmm_free(low);
        return 0;
    }
    clear_page(pml4);
    clear_page(pdpt);
    clear_page(low);
    entry_t *low_entries = phys_to_virt(low);
    for (uint32_t i = 0; i < LOW_ENTRIES; ++i)
        low_entries[i] = kernel_low[i];
    entry_t *pdpt_entries = phys_to_virt(pdpt);
    pdpt_entries[0] = low | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
    pdpt_entries[KERNEL_GIB] = kernel_pdpt[KERNEL_GIB];
    entry_t *pml4_entries = phys_to_virt(pml4);
    pml4_entries[0] = pdpt | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
    return pml4;
}

void vmm_destroy(uint32_t directory)
{
    if (!directory || directory == current_directory())
        return;
    entry_t *pml4 = phys_to_virt(directory);
    uint32_t pdpt_frame = table_of(pml4[0]);
    entry_t *pdpt = phys_to_virt(pdpt_frame);
    for (uint32_t gib = 0; gib < KERNEL_GIB; ++gib)
    {
        if (!(pdpt[gib] & PAGE_PRESENT))
            continue;
        entry_t *directory_entries = phys_to_virt(table_of(pdpt[gib]));
        for (uint32_t i = gib ? 0 : LOW_ENTRIES; i < 512; ++i)
        {
            if (!(directory_entries[i] & PAGE_PRESENT))
                continue;
            entry_t *pages = phys_to_virt(table_of(directory_entries[i]));
            for (uint32_t page = 0; page < 512; ++page)
                if ((pages[page] & PAGE_PRESENT) && !(pages[page] & PAGE_SHARED))
                    pmm_free(table_of(pages[page]));
            pmm_free(table_of(directory_entries[i]));
        }
        pmm_free(table_of(pdpt[gib]));
    }
    pmm_free(pdpt_frame);
    pmm_free(directory);
}

uint32_t vmm_table_frames(uint32_t directory)
{
    if (!directory)
        return 0;
    uint32_t frames = 3; /* PML4, PDPT and the directory of the first GiB */
    entry_t *pml4 = phys_to_virt(directory);
    entry_t *pdpt = phys_to_virt(table_of(pml4[0]));
    for (uint32_t gib = 0; gib < KERNEL_GIB; ++gib)
    {
        if (!(pdpt[gib] & PAGE_PRESENT))
            continue;
        frames += gib ? 1u : 0u;
        const entry_t *directory_entries = phys_to_virt(table_of(pdpt[gib]));
        for (uint32_t i = gib ? 0 : LOW_ENTRIES; i < 512; ++i)
            frames += (directory_entries[i] & PAGE_PRESENT) ? 1u : 0u;
    }
    return frames;
}

void vmm_activate(uint32_t directory)
{
    if (directory != current_directory())
        __asm__ volatile("mov %0, %%cr3" : : "r"((uint64_t)directory) : "memory");
}

static entry_t *page_entry(uint32_t directory, uint32_t virtual_address, bool create)
{
    if (virtual_address < USER_BASE || virtual_address >= USER_LIMIT || !directory)
        return 0;
    entry_t *pml4 = phys_to_virt(directory);
    entry_t *pdpt = phys_to_virt(table_of(pml4[0]));
    entry_t *level = &pdpt[virtual_address >> 30];
    for (unsigned depth = 0; depth < 2; ++depth)
    {
        if (!(*level & PAGE_PRESENT))
        {
            if (!create)
                return 0;
            uint32_t frame = pmm_alloc();
            if (!frame)
                return 0;
            clear_page(frame);
            *level = frame | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
        }
        entry_t *table = phys_to_virt(table_of(*level));
        level = &table[virtual_address >> (depth ? 12 : 21) & 511u];
    }
    return level;
}

bool vmm_map(uint32_t directory, uint32_t virtual_address, uint32_t physical, uint32_t flags)
{
    entry_t *entry = page_entry(directory, virtual_address, true);
    if (!entry)
        return false;
    *entry = (physical & ~0xFFFu) | (flags & 0xFFFu) | PAGE_PRESENT | (flags & PAGE_NOEXEC ? nx_bit : 0);
    if (directory == current_directory())
        flush(virtual_address);
    return true;
}

bool vmm_fork(uint32_t from, uint32_t to)
{
    entry_t *pml4 = phys_to_virt(from);
    entry_t *pdpt = phys_to_virt(table_of(pml4[0]));
    bool ok = true;
    for (uint32_t gib = 0; gib < KERNEL_GIB && ok; ++gib)
    {
        if (!(pdpt[gib] & PAGE_PRESENT))
            continue;
        entry_t *directory_entries = phys_to_virt(table_of(pdpt[gib]));
        for (uint32_t i = gib ? 0 : LOW_ENTRIES; i < 512 && ok; ++i)
        {
            if (!(directory_entries[i] & PAGE_PRESENT))
                continue;
            entry_t *pages = phys_to_virt(table_of(directory_entries[i]));
            for (uint32_t page = 0; page < 512 && ok; ++page)
            {
                entry_t entry = pages[page];
                if (!(entry & PAGE_PRESENT))
                    continue;
                uint32_t address = gib << 30 | i << 21 | page << 12;
                if ((entry & PAGE_SHARED) || !pmm_share(table_of(entry)))
                {
                    ok = false;
                    break;
                }
                if (entry & PAGE_WRITE)
                    entry = (entry & ~(entry_t)PAGE_WRITE) | PAGE_COW;
                pages[page] = entry;
                entry_t *target = page_entry(to, address, true);
                if (!target)
                {
                    pmm_free(table_of(entry)); /* the share just taken */
                    ok = false;
                    break;
                }
                *target = entry;
            }
        }
    }
    /* the parent's pages lost their write right: forget what the processor cached */
    if (from == current_directory())
        __asm__ volatile("mov %%cr3, %%rax\n mov %%rax, %%cr3" : : : "rax", "memory");
    return ok;
}

uint32_t vmm_lookup(uint32_t directory, uint32_t virtual_address)
{
    entry_t *entry = page_entry(directory, virtual_address, false);
    return entry ? (uint32_t)*entry : 0;
}

void vmm_unmap(uint32_t directory, uint32_t virtual_address)
{
    entry_t *entry = page_entry(directory, virtual_address, false);
    if (!entry || !(*entry & PAGE_PRESENT))
        return;
    if (!(*entry & PAGE_SHARED))
        pmm_free(table_of(*entry));
    *entry = 0;
    if (directory == current_directory())
        flush(virtual_address);
}

void vmm_prune(uint32_t directory, uint32_t start, uint32_t end)
{
    entry_t *pml4 = phys_to_virt(directory);
    if (!(pml4[0] & PAGE_PRESENT))
        return;
    entry_t *pdpt = phys_to_virt(table_of(pml4[0]));
    if (!(pdpt[0] & PAGE_PRESENT) || end > 0x40000000u)
        return;
    entry_t *directory_entries = phys_to_virt(table_of(pdpt[0]));
    bool changed = false;
    for (uint32_t i = start >> 21; i < 512 && (i << 21) < end; ++i)
    {
        if (i < LOW_ENTRIES || !(directory_entries[i] & PAGE_PRESENT))
            continue;
        const entry_t *table = phys_to_virt(table_of(directory_entries[i]));
        bool empty = true;
        for (uint32_t j = 0; j < 512 && empty; ++j)
            empty = table[j] == 0;
        if (!empty)
            continue;
        pmm_free(table_of(directory_entries[i]));
        directory_entries[i] = 0;
        changed = true;
    }
    if (changed && directory == current_directory())
        __asm__ volatile("mov %0, %%cr3" : : "r"((uint64_t)directory) : "memory");
}

bool vmm_map_device(uint32_t offset, uint64_t physical, uint32_t size)
{
    if (offset % PAGE_SIZE || physical % PAGE_SIZE || offset > DEVICE_SIZE ||
        size > DEVICE_SIZE - offset)
        return false;
    for (uint32_t page = 0; page < (size + PAGE_SIZE - 1) / PAGE_SIZE; ++page)
    {
        uint32_t index = offset / PAGE_SIZE + page;
        device_tables[index / 512][index % 512] =
            (physical + (uint64_t)page * PAGE_SIZE) | PAGE_PRESENT | PAGE_WRITE | nx_bit;
        flush(DEVICE_BASE + index * PAGE_SIZE);
    }
    smp_tlb_changed();
    return true;
}

bool vmm_map_registers(uint32_t offset, uint64_t physical, uint32_t size)
{
    if (!vmm_map_device(offset, physical, size))
        return false;
    for (uint32_t page = 0; page < (size + PAGE_SIZE - 1) / PAGE_SIZE; ++page)
    {
        uint32_t index = offset / PAGE_SIZE + page;
        device_tables[index / 512][index % 512] |= PAGE_UNCACHED;
        flush(DEVICE_BASE + index * PAGE_SIZE);
    }
    smp_tlb_changed();
    return true;
}

#define MSR_PAT 0x277u
#define PAT_WRITE_COMBINING 0x01u
static bool pat_ready;

void vmm_pat_init(void)
{
    uint32_t eax = 1, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (!(edx & (1u << 16)))
        return;
    uint32_t low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(MSR_PAT));
    /* entry 1 (PWT without PCD) from write-through to write-combining; the others keep the
       power-on values the page tables use (0 write-back, 3 uncached for PWT|PCD). No page
       uses entry 1 before this, so caches and TLBs hold nothing of it; they are emptied anyway,
       as the manuals ask when PAT changes. */
    low = (low & ~0xFF00u) | PAT_WRITE_COMBINING << 8;
    __asm__ volatile("wbinvd" ::: "memory");
    __asm__ volatile("wrmsr" : : "c"(MSR_PAT), "a"(low), "d"(high));
    __asm__ volatile("wbinvd" ::: "memory");
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
    pat_ready = true;
}

bool vmm_write_combining(void)
{
    return pat_ready;
}

bool vmm_device_write_combine(uint32_t offset, uint32_t size)
{
    if (!pat_ready || offset % PAGE_SIZE || offset > DEVICE_SIZE || size > DEVICE_SIZE - offset)
        return false;
    for (uint32_t page = 0; page < (size + PAGE_SIZE - 1) / PAGE_SIZE; ++page)
    {
        uint32_t index = offset / PAGE_SIZE + page;
        entry_t *entry = &device_tables[index / 512][index % 512];
        if (*entry & PAGE_PRESENT)
            *entry = (*entry & ~(entry_t)PAGE_UNCACHED) | PAGE_WRITE_COMBINE;
        flush(DEVICE_BASE + index * PAGE_SIZE);
    }
    smp_tlb_changed();
    return true;
}

void vmm_unmap_device(uint32_t offset, uint32_t size)
{
    if (offset % PAGE_SIZE || offset > DEVICE_SIZE || size > DEVICE_SIZE - offset)
        return;
    for (uint32_t page = 0; page < (size + PAGE_SIZE - 1) / PAGE_SIZE; ++page)
    {
        uint32_t index = offset / PAGE_SIZE + page;
        device_tables[index / 512][index % 512] = 0;
        flush(DEVICE_BASE + index * PAGE_SIZE);
    }    smp_tlb_changed();
}
