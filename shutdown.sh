#!/bin/bash

# Used to unload the vvsfs kernel module

# Variables
MODULE_DIR="."  # Directory containing vvsfs.c and Makefile
MODULE_NAME="vvsfs.ko"                  # Name of the compiled module
MOUNT_POINT="./testdir"  # Path to the directory where vvsfs is mounted
DISK_IMAGE="vvsfs.raw"         # Path to the vvsfs disk image

# Recompile the module using custom Makefile
sudo dmesg -C

echo "Recompiling vvsfs kernel module using custom Makefile..."
cd $MODULE_DIR

# Unmount the filesystem if it's mounted
if mount | grep $MOUNT_POINT &> /dev/null; then
    echo "Unmounting vvsfs filesystem from $MOUNT_POINT..."
    sudo umount $MOUNT_POINT
fi

# Check if module is loaded, if yes, unload it
if lsmod | grep "vvsfs" &> /dev/null ; then
    echo "Unloading old vvsfs module..."
    sudo rmmod vvsfs
fi
