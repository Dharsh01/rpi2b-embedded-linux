#!/bin/sh

set -u
set -e

# Add a console on tty1
if [ -e ${TARGET_DIR}/etc/inittab ]; then
    grep -qE '^tty1::' ${TARGET_DIR}/etc/inittab || \
	sed -i '/GENERIC_SERIAL/a\
tty1::respawn:/sbin/getty -L  tty1 0 vt100 # HDMI console' ${TARGET_DIR}/etc/inittab
# systemd doesn't use /etc/inittab, enable getty.tty1.service instead
elif [ -d ${TARGET_DIR}/etc/systemd ]; then
    mkdir -p "${TARGET_DIR}/etc/systemd/system/getty.target.wants"
    ln -sf /lib/systemd/system/getty@.service \
       "${TARGET_DIR}/etc/systemd/system/getty.target.wants/getty@tty1.service"
fi

# Path to mkimage tool in the host directory
MKIMAGE=$HOST_DIR/bin/mkimage

# Convert the text boot.cmd into binary boot.scr
if [ -f board/raspberrypi2/boot.cmd ]; then
    $MKIMAGE -A arm -O linux -T script -C none -a 0 -e 0 \
        -n "RPi Boot Script" \
        -d board/raspberrypi2/boot.cmd \
        ${BINARIES_DIR}/boot.scr
    echo "Successfully generated boot.scr"
else
    echo "Error: board/raspberrypi2/boot.cmd not found!"
fi
