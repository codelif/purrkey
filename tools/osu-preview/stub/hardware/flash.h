#pragma once
#define FLASH_SECTOR_SIZE 4096
#define FLASH_PAGE_SIZE 256
#define PICO_FLASH_SIZE_BYTES (4*1024*1024)
#define XIP_BASE 0x10000000
static inline void flash_range_erase(unsigned a, unsigned n) {}
static inline void flash_range_program(unsigned a, const void *p, unsigned n) {}
