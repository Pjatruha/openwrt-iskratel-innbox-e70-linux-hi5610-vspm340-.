# OpenWrt / Mainline Linux Porting for Iskratel Innbox E70

This repository documents the hardware reverse-engineering and mainline Linux / OpenWrt porting effort for the **Iskratel Innbox E70** wireless router (based on the **HiSilicon Hi5610 / Triductor VSPM340** SoC).

> **Warning:** This is an active work-in-progress research project. There are currently **no ready-to-flash OpenWrt firmware images**. Flashing experimental kernels directly to NAND without a full flash backup and UART access can brick your device.

## Porting Status

* **Bootloader (`Hi-Boot V1.5.7`):** Unlocked (`NONSEC` mode), accessible via UART (`Ctrl+C`), supports `tftp`, `bootm`, `go`.
* **CPU (`ARMv7 Cortex-A9`):** Dual-core (`Chip_id: 0x56102110`), 1795.68 BogoMIPS per core.
* **RAM (`128 MB DDR`):** Linux usable RAM mapped at `0x81200000 - 0x87ffffff` (110 MB).
* **Serial (`UART`):** Active console on `ttyAMA1` (`0x1010f000`), `115200 8N1`.
* **NAND Flash (`Winbond 128 MiB`):** `TRID Nand Flash Controller V600` (`0x10a30000`, `0x20000000`).
* **Ethernet / Switch:** In progress (uses proprietary `hi_keth.ko`, `hi_kmdio.ko`, `hi_sdk_l0..l2.ko`).
* **Wi-Fi 2.4 GHz (`MT7603EN`):** Supported via mainline `mt7603e` once PCIe1 (`0x58000000`) is initialized.
* **Wi-Fi 5 GHz (`MT7612EN / MT7662E`):** Supported via mainline `mt76x2e` once PCIe0 (`0x40000000`) is initialized.
* **USB 3.0 (`xHCI`):** Mapped at `0x10a50000`, IRQ 71 (`generic-xhci`).

## MMIO Address Map & Interrupts (`ARM GIC`)

* `0x1010e000 - 0x1010efff`: `uart-dw` (`ttyAMA0`, IRQ 77)
* `0x1010f000 - 0x1010ffff`: `uart-dw` (`ttyAMA1` active console, IRQ 78)
* `0x10a30000 - 0x10a30100`: `hi_nfc` (NAND registers)
* `0x10a50000 - 0x10a5ffff`: `hiusb3.0` (`xhci-hcd`, IRQ 71)
* `0x20000000 - 0x20002400`: `hi_nfc` (NAND data window)
* `0x40000000 - 0x409fffff`: `PCIE0` memory space (5 GHz Wi-Fi, IRQ 91)
* `0x58000000 - 0x589fffff`: `PCIE1` memory space (2.4 GHz Wi-Fi, IRQ 95)
* `0x81200000 - 0x87ffffff`: System RAM (`Kernel text` at `0x81224000`)
* **Other IRQs:** `66-68` (L2 Cache), `79` (System Timer), `115-116` (ARM 10ms timers), `120-121` (`eth0-vp0/vp1`), `150` (`ipcdrv`), `152` (`hi_dying_gasp`).

## NAND Partition Layout (`128 MiB`)

* `mtd0` (`0x00480000`, 42 MB): `rootfs` (JFFS2)
* `mtd1` (`0x00000000`, 128 MB): `all` (Full NAND image)
* `mtd2` (`0x07b00000`, 1 MB): `config` (NVRAM)
* `mtd3` (`0x07c00000`, 512 KB): `equip` (Factory MACs & S/N)
* `mtd4` (`0x07d80000`, 512 KB): `upgflag` (Boot state)
* `mtd5` (`0x00000000`, 512 KB): `blrom` (BootROM + Hi-Boot)
* `mtd6` (`0x00080000`, 512 KB): `rootfstag` (Image header / CRC)
* `mtd7` (`0x05b80000`, 1 MB): `reserved`
* `mtd8` (`0x00000000`, 128 MB): `html`
* `mtd9` (`0x07c80000`, 1 MB): `wlanrf` (Wi-Fi RF EEPROM)
* `mtd10` (`0x00180000`, 3 MB): `kernel` (Primary `uImage`)
* `mtd11` (`0x02e80000`, 3 MB): `kernelbak` (Backup `uImage`)

## UART & TFTP Boot Workflow

* **Serial:** `115200` baud, `8N1`, `3.3V` TTL (do **not** connect VCC). Press `Ctrl+C` at power-on to enter `hi #`.
* **Default Network:** Router `192.168.1.1`, TFTP Server `192.168.1.10` (disable TFTP option negotiation on server).
* **Load to RAM:**
  ```text
  hi # tftp 0xc3000000 uImage
  hi # bootm 0xc3000000
  ```

## Roadmap

1. **[Done]** Dump NAND partitions and extract stock kernel modules.
2. **[Done]** Establish UART console and TFTP RAM boot workflow.
3. **[Next]** Build minimal OpenWrt `initramfs` image with `CONFIG_DEBUG_LL` & `CONFIG_EARLY_PRINTK` (`0x1010f000`).
4. **[TODO]** Reverse-engineer `hi_kbasic.ko`, `hi_keth.ko`, `hi_kmdio.ko`, and `hi_sdk_l0.ko` for GIC, timers, pinmux (`0x14900xxx` / `0x10100xxx`), and Ethernet registers.
5. **[TODO]** Write `hi5610-iskratel-innbox-e70.dts` and bring up PCIe (`mt76`) and USB 3.0 (`xhci`).
