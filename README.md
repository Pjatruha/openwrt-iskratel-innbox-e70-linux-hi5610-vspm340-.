# OpenWrt / Mainline Linux Porting for Iskratel Innbox E70

This repository documents the hardware reverse-engineering and mainline Linux / OpenWrt porting effort for the **Iskratel Innbox E70** wireless router (based on the **HiSilicon Hi5610 / Triductor VSPM340** SoC, SDK branch `hsan_v307`).

> **Warning:** This is an active work-in-progress research project. There are currently **no ready-to-flash OpenWrt firmware images**. Flashing experimental kernels directly to NAND without a full flash backup and UART access can brick your device.

## Porting Status

* **Bootloader (`Hi-Boot V1.5.7`):** Unlocked (`NONSEC` mode), accessible via UART (`Ctrl+C`), supports `tftp`, `bootm`, `go`.
* **CPU (`ARMv7 Cortex-A9`):** Dual-core (`Chip_id: 0x56102110`), 1795.68 BogoMIPS per core.
* **RAM (`128 MB DDR`):** Linux usable RAM mapped at `0x81200000 - 0x87ffffff` (110 MB).
* **Serial (`UART`):** Active console on `ttyAMA1` (`0x1010f000`), `115200 8N1`.
* **Mainline Kernel Bring-up (`Linux 6.6`):** Building minimal `uImage` with `CONFIG_DEBUG_LL` & `EARLY_PRINTK` for TFTP RAM testing.
* **NAND Flash (`Winbond 128 MiB`):** `TRID Nand Flash Controller V600` (`0x10a30000`, `0x20000000`).
* **Ethernet / Switch:** MMIO base addresses mapped from `hi_keth.ko`, `hi_kmdio.ko`, and `hi_sdk_l0.ko`.
* **Wi-Fi 2.4 GHz (`MT7603EN`):** Supported via mainline `mt7603e` once PCIe1 (`0x58000000`) is initialized.
* **Wi-Fi 5 GHz (`MT7612EN / MT7662E`):** Supported via mainline `mt76x2e` once PCIe0 (`0x40000000`) is initialized.
* **USB 3.0 (`xHCI`):** Mapped at `0x10a50000`, IRQ 71 (`generic-xhci`).

## MMIO Address Map (Kernel + Reverse-Engineered `.ko` Modules)

### Core Peripherals (`/proc/iomem`)
* `0x1010e000 - 0x1010efff`: `uart-dw` (`ttyAMA0`, IRQ 77)
* `0x1010f000 - 0x1010ffff`: `uart-dw` (`ttyAMA1` active console, IRQ 78)
* `0x10a30000 - 0x10a30100`: `hi_nfc` (NAND Flash Controller registers)
* `0x10a50000 - 0x10a5ffff`: `hiusb3.0` (`xhci-hcd`, IRQ 71)
* `0x20000000 - 0x20002400`: `hi_nfc` (NAND Flash Controller buffer/data window)
* `0x40000000 - 0x409fffff`: `PCIE0` memory space (5 GHz Wi-Fi `MT7662E`, IRQ 91)
* `0x58000000 - 0x589fffff`: `PCIE1` memory space (2.4 GHz Wi-Fi `MT7603E`, IRQ 95)
* `0x81200000 - 0x87ffffff`: System RAM (`Kernel text` at `0x81224000`)

### Reverse-Engineered Network & SoC Registers (`hi_keth.ko`, `hi_kmdio.ko`, `hi_sdk_l0.ko`)
* `0x10a70000` (size `0x3cc`): Ethernet MAC / DMA engine (`hi_eth_drv_init`, CRG reset ID `0x21`, IRQs `120` & `121` for `eth0-vp0/vp1`).
* `0x11001000 - 0x11381000`: System control, pinmux, and Clock/Reset Generator (CRG) blocks (`hi_kernel_sd56xx_map_init`).
* `0x12000000 - 0x12506008`: Hardware Packet Engine / Queue Manager / Parser / Traffic Manager (`sd56xx`).
* `0x14080000 - 0x14300400`: Embedded Ethernet Switch port blocks (6 ports spaced by `0x80000`: `0x14080000`, `0x14100000`, `0x14180000`, `0x14200000`, `0x14280000`, `0x14300000`).
* `0x14380000` (size `0x14`): `MDIO0` bus controller (`hi_kernel_mdio_init`, enabled by writing `1` to offset `0x0`).
* `0x14400000` (size `0x14`): `MDIO1` bus controller (`hi_kernel_mdio_init`, enabled by writing `1` to offset `0x0`).

### Interrupts (`ARM GIC`)
* `66-68`: L2 Cache Controller (`L2 com`, `L2 chk0`, `L2 chk1`)
* `71`: `xhci-hcd:usb1` (USB 3.0)
* `78`: `uart-dw` (`ttyAMA1` serial console)
* `79`: `vspm3xx System Timer Tick, Free Timer, watchdog`
* `91`: `rai0` (PCIe0 / MT7662E 5 GHz Wi-Fi)
* `95`: `ra0` (PCIe1 / MT7603E 2.4 GHz Wi-Fi)
* `115-116`: `arm_10ms_int1`, `arm_10ms_int0`
* `120-121`: `eth0-vp0`, `eth0-vp1` (Ethernet MAC/DMA)
* `150`: `ipcdrv` (DSP IPC)
* `152`: `hi_dying_gasp`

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
3. **[Done]** Map Ethernet (`0x10a70000`), Switch (`0x14080000..0x14300000`), and MDIO (`0x14380000`/`0x14400000`) base registers from `.ko` modules.
4. **[In Progress]** Boot minimal mainline Linux `6.6` `uImage` with `CONFIG_DEBUG_LL` & `CONFIG_EARLY_PRINTK` (`0x1010f000`) via TFTP.
5. **[TODO]** Extract ARM GIC and System Timer base addresses from stock `vmlinux` (`mtd10_kernel.bin`) and complete `hi5610-iskratel-innbox-e70.dts`.
6. **[TODO]** Bring up `initramfs` shell, USB 3.0 (`xhci`), PCIe (`mt76`), and mainline Ethernet driver.
