/* Description of one lifted PE module, emitted by tools/lifter as <prefix>_table.c. */
#ifndef X86_MODULE_H
#define X86_MODULE_H

#include "x86.h"

typedef struct X86FuncEntry {
    uint32_t addr;
    X86Fn fn;
} X86FuncEntry;

typedef struct X86ImportEntry {
    uint32_t slot;          /* guest address of the import table slot */
    const char *dll;        /* upper case, no extension */
    const char *name;
} X86ImportEntry;

typedef struct X86Module {
    const char *file;
    uint32_t base, size, entry;
    uint32_t code_lo, code_hi;
    const X86FuncEntry *funcs;      /* sorted by address */
    uint32_t nfuncs;
    const X86ImportEntry *imports;
    uint32_t nimports;
} X86Module;

#endif
