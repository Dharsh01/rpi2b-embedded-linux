# 1. Load the Linux kernel zImage from the FAT32 partition into RAM
fatload mmc 0:1 ${kernel_addr_r} zImage

# 2. Tell U-Boot to use the firmware's overlay-patched DTB address directly
fdt addr ${fdt_addr}
fdt resize

# 3. Set your standard boot arguments
setenv bootargs "console=ttyAMA0,115200 root=/dev/mmcblk0p2 rootwait"

# 4. Boot into Linux passing the kernel address and the firmware's FDT pointer
bootz ${kernel_addr_r} - ${fdt_addr}
