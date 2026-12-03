/* Guest heap: hands out ranges of the guest arena. Bookkeeping lives on the host side so
 * guest code cannot corrupt it. First-fit over an address-ordered block list. */
#include <stdlib.h>

#include "rt.h"

typedef struct Block {
    uint32_t addr, size;
    int used;
    struct Block *next;
} Block;

static Block *g_blocks;
static uint32_t g_used;

void galloc_init(uint32_t lo, uint32_t hi) {
    g_blocks = (Block *)calloc(1, sizeof(Block));
    g_blocks->addr = lo;
    g_blocks->size = hi - lo;
}

uint32_t galloc_used(void) { return g_used; }

uint32_t galloc_aligned(uint32_t size, uint32_t align) {
    Block *b;
    if (!size) size = 1;
    size = (size + 15u) & ~15u;
    for (b = g_blocks; b; b = b->next) {
        uint32_t start, pad;
        if (b->used) continue;
        start = (b->addr + align - 1) & ~(align - 1);
        pad = start - b->addr;
        if (b->size < pad || b->size - pad < size) continue;
        if (pad) {
            Block *n = (Block *)calloc(1, sizeof(Block));
            n->addr = start; n->size = b->size - pad; n->next = b->next;
            b->size = pad; b->next = n;
            b = n;
        }
        if (b->size > size) {
            Block *n = (Block *)calloc(1, sizeof(Block));
            n->addr = b->addr + size; n->size = b->size - size; n->next = b->next;
            b->size = size; b->next = n;
        }
        b->used = 1;
        g_used += b->size;
        memset(X86_PTR(b->addr), 0, b->size);
        return b->addr;
    }
    return 0;
}

uint32_t galloc(uint32_t size) { return galloc_aligned(size, 16); }

static Block *find(uint32_t addr, Block **prev) {
    Block *b, *p = NULL;
    for (b = g_blocks; b; p = b, b = b->next)
        if (b->addr == addr && b->used) { if (prev) *prev = p; return b; }
    return NULL;
}

uint32_t gsize(uint32_t addr) {
    Block *b = find(addr, NULL);
    return b ? b->size : 0;
}

void gfree(uint32_t addr) {
    Block *p, *b = find(addr, &p);
    if (!b) return;
    b->used = 0;
    g_used -= b->size;
    if (b->next && !b->next->used) {
        Block *n = b->next;
        b->size += n->size; b->next = n->next; free(n);
    }
    if (p && !p->used) {
        p->size += b->size; p->next = b->next; free(b);
    }
}

uint32_t grealloc(uint32_t addr, uint32_t size) {
    uint32_t old = gsize(addr), n;
    if (!addr) return galloc(size);
    if (!old) return 0;
    if (size <= old) return addr;
    n = galloc(size);
    if (!n) return 0;
    memcpy(X86_PTR(n), X86_PTR(addr), old);
    gfree(addr);
    return n;
}

uint32_t gstrdup(const char *s) {
    uint32_t n = (uint32_t)strlen(s) + 1, a = galloc(n);
    if (a) memcpy(X86_PTR(a), s, n);
    return a;
}
