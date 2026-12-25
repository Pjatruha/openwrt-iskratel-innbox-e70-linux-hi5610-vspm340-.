OpenWrt / Mainline Linux Porting for Iskratel Innbox E70

This repository documents the hardware reverse-engineering and mainline Linux / OpenWrt porting effort for the Iskratel Innbox E70 wireless router (based on the HiSilicon Hi5610 / Triductor VSPM340 SoC).
Warning: This is an active work-in-progress research project. There are currently no ready-to-flash OpenWrt firmware images. Flashing experimental kernels directly to NAND without a full flash backup and UART access can brick your device.

Porting Status


Component	Hardware / Chip	Current Status	Notes
Bootloader
	Hi-Boot V1.5.7 (NONSEC)	Unlocked	Accessible via UART (Ctrl+C), supports tftp, bootm, go
CPU
	Dual-Core ARM Cortex-A9 (ARMv7)	Identified	Chip_id: 0x56102110, 1795.68 BogoMIPS per core
RAM
	128 MB DDR	Identified	Linux usable RAM mapped at 0x81200000 - 0x87ffffff (110 MB)
Serial (UART)
	Synopsys DesignWare APB UART	Working	Console on ttyAMA1 (0x1010f000), 115200 8N1
NAND Flash
	Winbond 128 MiB 3.3V (0xEFF10095)	Mapped	TRID Nand Flash Controller V600 (0x10a30000, 0x20000000)
Ethernet / Switch
	Embedded HiSilicon / Triductor MAC	In Progress	Uses proprietary hi_keth.ko, hi_kmdio.ko, hi_sdk_l0..l2.ko
Wi-Fi (2.4 GHz)
	MediaTek MT7603EN (PCIe)	Supported	Mainline mt7603e driver available once PCIe1 (0x58000000) is up
Wi-Fi (5 GHz)
	MediaTek MT7612EN / MT7662E (PCIe)	Supported	Mainline mt76x2e driver available once PCIe0 (0x40000000) is up
USB 3.0
	Embedded xHCI Host Controller	Mapped	0x10a50000, IRQ 71 (standard generic-xhci)
VoIP / FXS
	Microsemi Le9641PQC + VSPM3xx DSP	Low Priority	Proprietary DSP firmware (VSPM3xx.bin) & hi_kslic.ko

Porting StatusЭкспортировать в Таблицы

Hardware Specifications & Memory Map


CPU & System

• SoC: HiSilicon Hi5610 / Triductor VSPM340 (hsan-5115 family, Chip_id: 0x56102110)
• Architecture: ARMv7-A (Dual-core Cortex-A9, 0x414fc091, rev 1)
• Stock Kernel: Linux 2.6.30 (gcc 4.4.6)
• Boot Mode: NONSEC (No cryptographic signature verification on kernel/rootfs; simple CRC check only)

MMIO Address Map (/proc/iomem)


Address Range	Size	Peripheral / Description
0x1010e000 - 0x1010efff
	4 KB	uart-dw (ttyAMA0, IRQ 77)
0x1010f000 - 0x1010ffff
	4 KB	uart-dw (ttyAMA1 - active serial console, IRQ 78)
0x10a30000 - 0x10a30100
	256 B	hi_nfc (NAND Flash Controller registers)
0x10a50000 - 0x10a5ffff
	64 KB	hiusb3.0 (xhci-hcd, IRQ 71)
0x20000000 - 0x20002400
	9 KB	hi_nfc (NAND Flash Controller buffer/data window)
0x40000000 - 0x409fffff
	10 MB	PCIE0 memory space (5 GHz Wi-Fi MT7662E, IRQ 91)
0x58000000 - 0x589fffff
	10 MB	PCIE1 memory space (2.4 GHz Wi-Fi MT7603E, IRQ 95)
0x81200000 - 0x87ffffff
	110 MB	System RAM (Kernel text at 0x81224000)

MMIO Address Map (/proc/iomem)Экспортировать в Таблицы

Interrupts (ARM GIC)

• IRQ 66–68: L2 Cache Controller (L2 com, L2 chk0, L2 chk1)
• IRQ 71: xhci-hcd:usb1 (USB 3.0)
• IRQ 78: uart-dw (ttyAMA1 serial console)
• IRQ 79: vspm3xx System Timer Tick, Free Timer, watchdog
• IRQ 91: rai0 (PCIe0 / MT7662E 5 GHz Wi-Fi)
• IRQ 95: ra0 (PCIe1 / MT7603E 2.4 GHz Wi-Fi)
• IRQ 115–116: arm_10ms_int1, arm_10ms_int0
• IRQ 120–121: eth0-vp0, eth0-vp1 (Ethernet MAC/DMA)
• IRQ 150: ipcdrv (DSP IPC)
• IRQ 152: hi_dying_gasp

NAND Partition Layout (128 MiB)

• Flash Chip: Winbond 0xEF 0xF1 0x00 0x95 (128 MiB, Block: 128 KB, Page: 2048 B, OOB: 32 B, ECC: 4-bit)

MTD	Offset	Size	Name	Filesystem / Contents
mtd0
	0x00480000	0x02a00000 (42 MB)	rootfs	JFFS2 root filesystem
mtd1
	0x00000000	0x08000000 (128 MB)	all	Full NAND flash image
mtd2
	0x07b00000	0x00100000 (1 MB)	config	Persistent NVRAM configuration
mtd3
	0x07c00000	0x00080000 (512 KB)	equip	Factory MAC addresses & serial numbers
mtd4
	0x07d80000	0x00080000 (512 KB)	upgflag	Dual-boot / upgrade state flag
mtd5
	0x00000000	0x00080000 (512 KB)	blrom	BootROM + Hi-Boot V1.5.7 bootloader
mtd6
	0x00080000	0x00080000 (512 KB)	rootfstag	Firmware image header / CRC metadata
mtd7
	0x05b80000	0x00100000 (1 MB)	reserved	Reserved area
mtd8
	0x00000000	0x08000000 (128 MB)	html	Alias for full flash
mtd9
	0x07c80000	0x00100000 (1 MB)	wlanrf	Wi-Fi RF EEPROM calibration data
mtd10
	0x00180000	0x00300000 (3 MB)	kernel	Primary Linux kernel (uImage)
mtd11
	0x02e80000	0x00300000 (3 MB)	kernelbak	Backup Linux kernel (uImage)

NAND Partition Layout (128 MiB)Экспортировать в Таблицы

UART & Bootloader (Hi-Boot) Access


Serial Connection

• Settings: 115200 baud, 8N1, 3.3V TTL logic levels (do not connect VCC).
• Interrupting Boot: Press Ctrl+C repeatedly immediately after power-on until the hi # prompt appears.

Bootloader Environment & TFTP Loading

Default network configuration in Hi-Boot:
• Router IP (ipaddr): 192.168.1.1
• TFTP Server IP (serverip): 192.168.1.10
• Default Kernel Load Address: 0xc3000000 (virtual) / 0x81208000 (kernel entry point)
• Stock args_nand: mem=110M console=ttyAMA1,115200 root=mtd:rootfs ro rootfstype=jffs2
To load a test image into RAM via TFTP (disable TFTP option negotiation on your server):
text
hi # tftp 0xc3000000 uImage
hi # bootm 0xc3000000
Используйте код с осторожностью.

Roadmap & How to Contribute

1. [Done] Dump full NAND partitions and extract stock kernel modules (/lib/ko/).
2. [Done] Establish UART console and TFTP RAM boot workflow.
3. [Next] Build a minimal mainline Linux / OpenWrt initramfs image with CONFIG_DEBUG_LL & CONFIG_EARLY_PRINTK (0x1010f000) to get first serial output.
4. [TODO] Reverse-engineer hi_kbasic.ko, hi_keth.ko, hi_kmdio.ko, and hi_sdk_l0.ko to map the GIC, timers, pinmux (0x14900xxx / 0x10100xxx), and Ethernet DMA/Switch registers.
5. [TODO] Write a complete Device Tree (hi5610-iskratel-innbox-e70.dts) and bring up PCIe (mt76) and USB 3.0 (xhci).
Contributions, datasheets, or register maps for HiSilicon Hi5610 / SD5115 / SD5116 / Triductor VSPM340 are very welcome! Please open an Issue or Pull Request.
