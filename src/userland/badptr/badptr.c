/* badptr: adversarial user-pointer test.
 *
 * Passes invalid pointers (NULL, kernel addresses, unmapped-but-in-range
 * pages, a page that was just munmap'd) to syscalls and checks that each one
 * fails cleanly with -1 instead of killing the process or the kernel.
 *
 * Prints "BADPTR PASS" and exits 0 when the kernel survives everything.
 */
#include <stdio.h>
#include <unistd.h>
#include <sys/mman.h>

static int failures = 0;

static void expect_fail(int cond, const char* what)
{
    if (cond)
    {
        printf("BADPTR FAIL: %s\n", what);
        failures++;
    }
}

int main(void)
{
    /* Unmapped page inside the user address range. */
    expect_fail(write(1, (void*)0x48000000, 1) != -1, "write from unmapped page");
    /* Kernel address. */
    expect_fail(write(1, (void*)0xC0000000, 1) != -1, "write from kernel address");
    /* NULL. */
    expect_fail(write(1, (void*)0, 1) != -1, "write from NULL");

    /* A valid anonymous mapping works, then fails cleanly after munmap. */
    void* p = mmap(0, 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
    {
        printf("BADPTR FAIL: mmap\n");
        failures++;
    }
    else
    {
        ((char*)p)[0] = 'x';
        expect_fail(write(1, p, 0) != 0, "zero-length write on valid buffer");
        munmap(p, 4096);
        expect_fail(write(1, p, 1) != -1, "write after munmap");
    }

    if (failures == 0)
        printf("BADPTR PASS\n");
    return failures ? 1 : 0;
}
