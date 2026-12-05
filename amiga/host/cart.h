/* the cartridge as the port's own code reads it: rom_ptr (src/rom.h) for where a byte is, rom_contig for
 * how many bytes from there lie in one buffer. The Amiga build keeps the cartridge in segments
 * (amiga/tools/mem_be.py, amiga/notes/chip_budget.md step 5b), each its own buffer; a host build has it
 * in one block. rom_contig wants the byte's block kept: call rom_ptr first */
#pragma once
#include <stdint.h>
#include "rom.h"
#ifndef ROM_SEGMENTED
static inline uint32_t rom_contig(uint32_t addr) { return ROM_SIZE - addr; }
#endif
