# Raspberry Pi 2B — Custom Embedded Linux & Kernel Lab

An end-to-end Embedded Linux bring-up and kernel driver lab for the **Raspberry Pi 2B v1.2** (`BCM2836`/`BCM2837`, `arm32`), built from scratch using **Buildroot** instead of pre-built distributions. 

This repository documents the full boot pipeline—from custom **U-Boot** configuration and Device Tree overlays to out-of-tree platform drivers and a per-CPU software watchdog with lockless UART crash dumping.

---

## 🎯 Project Objectives
- Build a minimal, reproducible Embedded Linux image (`zImage`, BusyBox `rootfs`, `u-boot.bin`, `.dtb`) using Buildroot.
- Automate boot configuration and overlay packaging via custom `post-build.sh` and `post-image.sh` hooks.
- Develop, load, and debug out-of-tree Linux kernel modules directly on target hardware over a UART serial console (`ttyAMA0`, `115200` baud).
- Investigate low-level kernel mechanics: hardirq vs. softirq timers, IPIs, `ioremap()`ped peripheral access, and post-mortem crash offset analysis without full debug symbols.

---

## 🛠️ Hardware & Environment
| Component | Specification |
| :--- | :--- |
| **Target Board** | Raspberry Pi 2B v1.2 (Quad-Core ARM, `BCM2836`/`BCM2837`) |
| **Kernel Version** | Linux `6.1.61-v7` (ARM) |
| **Build System** | Buildroot (chosen over Yocto for lightweight iteration) |
| **Bootloader** | Custom U-Boot (`u-boot.bin`) + automated `boot.scr` (`mkimage`) |
| **Host Environment** | Ubuntu Lite VM (4 GB RAM, 20 GB disk) |
| **Debug Interface** | USB-to-TTL Serial Adapter (`ttyAMA0`, `115200` baud) |

---

## 📦 Key Modules & Architecture

### 1. Custom Buildroot Image & Boot Pipeline
- Configured `config.txt` with `kernel=u-boot.bin` and `enable_uart=1`.
- Replaced manual `fatload` / `bootz` boot sequences with an automated `boot.scr` generated via `mkimage` in `post-build.sh`.
- Automated `config-custom.txt` and Device Tree overlay packing via `post-image.sh` and `genimage`.
- Mounted `proc` and `sysfs` in the minimal BusyBox root filesystem.

### 2. GPIO Platform Driver & Device Tree Overlay (`pi_gpio_driver.ko`)
- Compiled custom overlay (`my_gpio_device.dtbo`) using `dtc -@`.
- Implemented a Linux platform driver controlling a breadboard LED via `gpio_desc` and `sysfs` interfaces.
- **Key Fix:** Resolved peripheral physical vs. bus address mismatch (`0x7e200000` VideoCore bus address vs. `0x3f200000` ARM physical address).

### 3. I2C NVMEM Framework Driver (AT24C256 EEPROM)
- Integrated an **AT24C256** I2C EEPROM module using the Linux kernel **NVMEM framework** (`at24` driver) rather than raw userspace I2C transfers.
- Configured the I2C device node and compatible string via Device Tree so the kernel automatically binds the EEPROM and exposes it to userspace through `sysfs` (`/sys/bus/nvmem/devices/...`).
- Verified persistent read/write operations directly from userspace across reboots.

### 4. Per-CPU Software Watchdog & Lockless UART Crash Dumper (`watchdog_module.ko`)
Built across four incremental phases on a quad-core target:
1. **Heartbeat & Supervision:** Pinned per-CPU kernel threads monitored by a distributed ring of `HRTIMER_MODE_REL_PINNED_HARD` timers using `cpumask_next`.
2. **Task & Register Capture:** Synchronous cross-CPU inspection via `smp_call_function_single` / IPIs to capture `cpu_curr(cpu)` and register state.
3. **Lockless Crash Dumping:** Direct polling of the `ioremap()`ped PL011 UART controller so crash logs flush even when the kernel scheduler or interrupts are wedged.
4. **Fault Injection:** Added a `debugfs` trigger to intentionally inject soft-lockups and verify watchdog recovery/dumping.

---

## 🚀 Repository Structure
```text
Raspberry-Pi-2B-Embedded-Linux/
├── board/
│   └── raspberrypi2/      # Modified post-build.sh, post-image.sh, config.txt, genimage cfg
├── configs/               # rpi2_custom_defconfig
├── dt_overlays/           # my_gpio_device.dts / .dtbo, AT24C256 I2C overlay
├── drivers/
│   ├── gpio_platform/     # pi_gpio_driver.c, Makefile
│   ├── i2c_nvmem/         # eeprom nvmem driver, consumer test driver, Makefile
│   └── watchdog/          # watchdog_module.c, Makefile
