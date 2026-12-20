# Robust GD32F103 flashing: page-by-page erase with retries, write, verify.
proc safe_erase {first last} {
  for {set p $first} {$p <= $last} {incr p} {
    set ok 0
    for {set i 0} {$i < 5} {incr i} {
      if {![catch {flash erase_sector 0 $p $p} err]} { set ok 1; break }
      echo "page $p erase retry $i: $err"
      sleep 100
    }
    if {!$ok} { error "page $p erase failed" }
  }
}
proc wt_flash {img} {
  flash probe 0
  set pages [expr {([file size $img] + 1023) / 1024}]
  safe_erase 0 [expr {$pages - 1}]
  flash write_bank 0 $img 0
  verify_image $img 0x08000000 bin
  echo "WT_FLASH_OK $img"
}

# Write an image at an offset (page aligned), erasing only the pages it covers; verify.
# usage: wt_flash_at image.bin 0x08003000   (provisioning page 12, slot A 0x08003400, slot B 0x08010000, ...)
proc wt_flash_at {img addr} {
  flash probe 0
  set off [expr {$addr - 0x08000000}]
  if {$off < 0 || ($off % 1024) != 0} { error "address must be page aligned inside flash" }
  set first [expr {$off / 1024}]
  set pages [expr {([file size $img] + 1023) / 1024}]
  safe_erase $first [expr {$first + $pages - 1}]
  flash write_bank 0 $img $off
  verify_image $img $addr bin
  echo "WT_FLASH_OK $img @ $addr"
}
