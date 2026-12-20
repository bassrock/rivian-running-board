/* App in slot B: image area 0x08010000, 50 KB (the trailer page follows). */
MEMORY
{
  rom (rx)  : ORIGIN = 0x08010000, LENGTH = 50K
  ram (rwx) : ORIGIN = 0x20000000, LENGTH = 20K - 16
}
INCLUDE sections.ld
