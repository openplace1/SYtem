#include "runtime.h"

/* ELF programs built with the SDK start here. The kernel leaves argc, the argv pointers, an
   empty environment and the auxiliary vector on the stack, as System V x86-64 does; main gets
   argc and argv, and app_api is ready for every other call. */
const app_api_t *app_user_api(void);
void app_finish(int code);
int main(int argc, char **argv);
void elf_start(uint64_t *stack) __attribute__((noreturn, used));

void elf_start(uint64_t *stack)
{
    const app_api_t *api = app_user_api();
    int code = -1;
    if (api)
    {
        app_bind(api);
        code = main((int)stack[0], (char **)(stack + 1));
    }
    app_finish(code);
    for (;;)
        __asm__ volatile("hlt");
}

__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xor %ebp, %ebp\n"
        "    mov %rsp, %rdi\n"
        "    and $-16, %rsp\n"
        "    call elf_start\n");
