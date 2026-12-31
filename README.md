# OpenWrt / Mainline Linux 6.6 Port for Iskratel Innbox E70

Mainline **Linux 6.6.166** and **OpenWrt** porting project for the **Iskratel Innbox E70** router built on the **HiSilicon Hi5610 / Triductor VSPM340** SoC (`chip_id = 0x56102110`, SDK branch `hsan_v307`).

> **Warning:** Active hardware research repository. No ready-to-flash OpenWrt images are available yet. Always keep a full NAND dump and UART console before writing to flash.

## Porting Status

- **Bootloader (`Hi-Boot V1.5.7`):** Unlocked (`NONSEC`), `Ctrl+C` UART prompt (`hi #`), supports `tftp`, `bootm`, `md`.
- **CPU & RAM:** ARMv7-A (`0x56102110`), 128 MB DDR (`0x81200000 - 0x87ffffff` usable by Linux, `0xC0000000` uncached alias in Hi-Boot).
- **Mainline Linux 6.6.166:** Boots to BusyBox `initramfs` (`CONFIG_ARM_APPENDED_DTB=y`, `clk_ignore_unused`).
- **Interrupts & Timers:** ARM GICv2 (`CBAR = 0x10180000`), SP804 timer (`IRQ 115`), and CRG watchdog (`0x1488006c`, `reboot -f` working).
- **Serial Console:** Active `dw-apb-uart` on `0x1010f000` (`115200 8N1`, `IRQ 78`).
- **MDIO & 5-Port GbE PHY:** Internal MDIO (`0x14380000`) initialized, 9980-word PHY patch loaded, 1000 Mbps Full Duplex physical link confirmed (`eth0.4` / LAN3).
- **Ethernet DMA (`0x10a70000`) & CFE Switch:** Custom `hi5610_eth` driver in progress; 256-entry TX/RX rings (`0xC000 | len` TX flags, `0x8000` RX flags), `IRQ 120`/`121` wired.
- **NAND, Wi-Fi & USB 3.0:** Planned after completing Ethernet packet forwarding (`hi_nfc` at `0x10a30000`, `MT7603E`/`MT7662E` over PCIe, `xhci` at `0x10a50000`).

## Hardware MMIO & Interrupt Map

### Core Peripherals
- `0x1010e000` / `0x1010f000`: DesignWare UART0 & active console UART1 (`115200 8N1`).
- `0x10180000`: ARM GICv2 (`0x10181000` Distributor, `0x10182000` CPU Interface).
- `0x10a30000` & `0x20000000`: NAND Flash Controller registers and data window.
- `0x10a50000`: USB 3.0 xHCI host controller.
- `0x40000000` & `0x58000000`: PCIe0 (`MT7662E` 5 GHz) and PCIe1 (`MT7603E` 2.4 GHz) memory windows.
- `0x81200000 - 0x87ffffff`: Usable Linux System RAM (kernel entry at `0x81208000`).

### Reverse-Engineered Network, CRG & Switch Registers
- `0x10a60000`: Switch-to-DMA bridge control block.
- `0x10a70000` (`size 0x3cc`): Ethernet DMA engine (`0x08` `DMA_CTRL = 0x000fffff`, `0x10 = 0x0000ff00`, `0x14 = 0x1`, `0x1c..0x58` RX/TX IRQ masks, `0x100..0x170` 8 RX rings, `0x200` + `0x250..0x2b0` 8 TX rings).
- `0x11000000 - 0x12506008`: CFE Packet Engine, indirect table window (`0x1120004c`), and L2/VLAN hardware tables.
- `0x14080000 - 0x14300400`: Six switch MAC port blocks (stride `0x80000`).
- `0x14380000` / `0x14400000`: Internal MDIO0 & MDIO1 controllers (5-port GbE PHY at addresses `1..5`).
- `0x14880000`: CRG Clock & Reset (`0x2c` bits 26–27 PHY reset `0=assert`/`1=run`, `0x30` bit 1 DMA reset, `0x6c` Watchdog).

### GIC Interrupt Numbers
- `66-68`: L2 Cache controller
- `71`: USB 3.0 xHCI
- `77-78`: UART0 & console UART1
- `79` & `115-116`: System timers & Watchdog
- `91` & `95`: PCIe0 (5 GHz Wi-Fi) & PCIe1 (2.4 GHz Wi-Fi)
- `120-121`: Ethernet DMA RX0..3 & RX4..7
- `150` & `152`: Voice DSP IPC & Dying Gasp

## DMA Descriptor Layout & Switch VLANs

### 16-Byte DMA Descriptor
Rings live in coherent DDR and pass direct physical addresses (`0x8xxxxxxx`, without the `0xC0000000` uncached offset):

```c
struct hi_hw_desc {
    __le16 len_flags;   /* TX: 0xC000 | len (OWN + FIRST/LAST); RX: 0x8000 (OWN) */
    __le16 reserved;
    __le32 buf_dma;     /* Physical DDR buffer pointer (0x8xxxxxxx) */
    __le32 word2;
    __le32 word3;
} __packed __aligned(16);
```

### Internal Switch Port VLANs (802.1Q)

Stock firmware separates switch ports using internal 0x8100 VLAN tags:
• eth0.1 (phyport 8): WAN
• eth0.2 (phyport 9, VID 2): LAN1
• eth0.3 (phyport 10, VID 3): LAN2
• eth0.4 (phyport 11, VID 4, phyid 0x2): LAN3 (default Hi-Boot TFTP port)
• eth0.5 (phyport 12, VID 5): LAN4

## NAND Flash Partition Map (128 MiB Winbond)

12 total MTD partitions (mtd0..mtd11) spanning the 128 MiB chip:
• mtd5 (0x00000000, 512 KB): BootROM & Hi-Boot
• mtd10 / mtd11 (0x00180000 / 0x02e80000, 3 MB each): Primary & backup uImage kernels
• mtd0 (0x00480000, 42 MB): Stock JFFS2 rootfs
• Remaining partitions (mtd2, mtd3, mtd4, mtd6, mtd7, mtd9): NVRAM config, factory MAC/serials (equip), boot flags, image tags, and Wi-Fi RF calibration (wlanrf)

## Build & UART / TFTP Boot Workflow

### 1. Build Kernel & Appended DTB (`uImage`)
```bash
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabi- -j$(nproc) Image dtbs
cat arch/arm/boot/Image arch/arm/boot/dts/hi5610-innbox-e70.dtb > Image-dtb
mkimage -A arm -O linux -T kernel -C none \
    -a 0x81208000 -e 0x81208000 \
    -n "OpenWrt Hi5610" \
    -d Image-dtb uImage
```
### 2. Boot via `Hi-Boot` TFTP
- **Serial:** `115200 8N1`, 3.3V TTL (press `Ctrl+C` at power-on to enter `hi #`).
- **Network:** Connect PC to **LAN3** (`eth0.4`), set PC static IP to `192.168.1.10/24` (router IP is `192.168.1.1`), disable TFTP option negotiation on the server.
- **Load & Run in RAM:**
  - `hi # tftp 0xc3000000 uImage`
  - `hi # bootm 0xc3000000`

## Roadmap

1. **[Done]** Dump NAND partitions, unpack `Hi-Boot V1.5.7`, and extract stock kernel modules.
2. **[Done]** Extract ARM GICv2 (`0x10180000`) and SP804 Timer bases from stock `vmlinux` and create `hi5610-innbox-e70.dts`.
3. **[Done]** Boot Linux 6.6.166 `uImage` (`CONFIG_ARM_APPENDED_DTB=y`, `clk_ignore_unused`) with BusyBox `initramfs` and working `reboot -f` watchdog.
4. **[Done]** Reverse-engineer MDIO (`0x14380000`), load 9980-word PHY patch, and bring up 1000 Mbps Full Duplex physical link.
5. **[In Progress]** Complete TX/RX packet flow in `hi5610_eth.c` (`0x10a70000` DMA + CFE switch forwarding).
6. **[TODO]** Enable NAND Flash (`0x10a30000`), PCIe (`MT7603E` / `MT7662E`), and USB 3.0 (`0x10a50000`), and build a full OpenWrt rootfs image.
