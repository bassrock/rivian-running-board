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
