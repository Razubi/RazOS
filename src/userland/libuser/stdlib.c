#include <stdlib.h>
#include <string.h>

static void swap_bytes(unsigned char* a, unsigned char* b, size_t size)
{
    for (size_t i = 0; i < size; i++)
    {
        unsigned char t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}

static void qsort_impl(unsigned char* base, size_t nmemb, size_t size,
                       int (*compar)(const void*, const void*))
{
    if (nmemb < 2)
        return;
    size_t mid = nmemb / 2;
    size_t last = nmemb - 1;
    if (compar(base, base + mid * size) > 0) swap_bytes(base, base + mid * size, size);
    if (compar(base + mid * size, base + last * size) > 0) swap_bytes(base + mid * size, base + last * size, size);
    if (compar(base, base + mid * size) > 0) swap_bytes(base, base + mid * size, size);
    swap_bytes(base + mid * size, base + last * size, size);
    unsigned char* pivot = base + last * size;

    size_t i = 0;
    for (size_t j = 0; j < last; j++)
    {
        if (compar(base + j * size, pivot) <= 0)
        {
            swap_bytes(base + i * size, base + j * size, size);
            i++;
        }
    }
    swap_bytes(base + i * size, base + last * size, size);
    if (i > 0)
        qsort_impl(base, i, size, compar);
    if (i + 1 < nmemb)
        qsort_impl(base + (i + 1) * size, nmemb - i - 1, size, compar);
}

/* weak: compat.c provides a strong qsort for the on-OS TCC runtime libc. */
__attribute__((weak))
void qsort(void* base, size_t nmemb, size_t size,
           int (*compar)(const void*, const void*))
{
    if (!base || !compar || size == 0)
        return;
    qsort_impl((unsigned char*)base, nmemb, size, compar);
}

void* bsearch(const void* key, const void* base, size_t nmemb, size_t size,
              int (*compar)(const void*, const void*))
{
    size_t lo = 0, hi = nmemb;
    while (lo < hi)
    {
        size_t mid = lo + (hi - lo) / 2;
        const void* p = (const unsigned char*)base + mid * size;
        int c = compar(key, p);
        if (c == 0)
            return (void*)p;
        if (c > 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}
