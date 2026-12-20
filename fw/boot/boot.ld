/* Bootloader: pages 0-11 (12 KB). RAM excludes the 16 B handoff block at the end. */
MEMORY
{
  rom (rx)  : ORIGIN = 0x08000000, LENGTH = 12K
  ram (rwx) : ORIGIN = 0x20000000, LENGTH = 20K - 16
}
INCLUDE sections.ld
