# M1 bring-up results (2026-12-19, bench, 3.3 V from Pi)

- Flash: page-by-page flasher works; image 3.7 KB at 0x08000000 (stock app/config untouched). Pre-M1 readback == Dec stock dump.
- Clock: RCC_CR 0x03036283 (HSE+PLL ready), CFGR 0x0005000A (PLL from HSE ×3 = 24 MHz). Uptime vs Pi over 60 s: 60058 vs 60063 ms.
- SWD: with our image running, a normal attach works (stock needed connect-under-reset).
- BLE module runs at 3.3 V, advertises as WTTB01234567890 (00:10:80:12:34:56), services FFE0 + FEE7, ATT MTU 23.
- Module sends `+CONNECTED\r\n` to the MCU on connect (expect a matching disconnect message).
- UART echo through module: 20-byte writes without response every 30 ms → 20000/20000 bytes exact (~620 B/s round trip).
  10 ms pacing → loss (11808/20000); unpaced → 5152/20000. Plan OTA/protocol with flow control (acks / write-with-response).
- CAN receive: not yet tested (needs a sender on JP3, or the truck).
