#!/bin/bash

# This script recompiles the vvsfs kernel module using the Makefile
# You may needs to pay attention to error message when you run this script 
# because this script will not handle them for you.

# Variables
MODULE_DIR="."  # Directory containing vvsfs.c and Makefile
MODULE_NAME="vvsfs.ko"                  # Name of the compiled module
MOUNT_POINT="./testdir"  # Path to the directory where vvsfs is mounted
DISK_IMAGE="mydisk.img"         # Path to the vvsfs disk image

# Recompile the module using the Makefile
sudo dmesg -C

echo "Recompiling vvsfs kernel module using Makefile..."
cd $MODULE_DIR

# Unmount the filesystem if it's mounted
if mount | grep $MOUNT_POINT &> /dev/null; then
    echo "Unmounting vvsfs filesystem from $MOUNT_POINT..."
    sudo umount -f $MOUNT_POINT
fi

# Check if module is loaded, if yes, unload it
if lsmod | grep "vvsfs" &> /dev/null ; then
    echo "Unloading old vvsfs module..."
    sudo rmmod vvsfs
fi

rm -rf $MOUNT_POINT
rm $DISK_IMAGE

echo "clean up remaining files..." 

make

# Load the new module
echo "Loading new vvsfs kernel module..."
sudo insmod $MODULE_NAME

mkdir $MOUNT_POINT
dd if=/dev/zero of=$DISK_IMAGE bs=1024 count=20484
./mkfs.vvsfs mydisk.img 


# Mount the filesystem
echo "Mounting vvsfs filesystem to $MOUNT_POINT..."
sudo mount -o loop -t vvsfs $DISK_IMAGE $MOUNT_POINT

echo "Done!"
