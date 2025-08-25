#!/bin/bash

# Similar to reload.sh, but used to implement basic test environment from scratch

# Variables
MODULE_DIR="."  # Directory containing vvsfs.c and Makefile
MODULE_NAME="vvsfs.ko"                  # Name of the compiled module
MOUNT_POINT="./testdir"  # Path to the directory where vvsfs is mounted
DISK_IMAGE="mydisk.img"         # Path to the vvsfs disk image

# Recompile the module using custom Makefile
sudo dmesg -C

echo "Initialing vvsfs kernel module using custom Makefile..."
cd $MODULE_DIR

rm -rf $MOUNT_POINT
rm $DISK_IMAGE

echo "clean up remaining files..." 

make

# Load the new module
echo "Loading vvsfs kernel module..."
sudo insmod $MODULE_NAME

mkdir $MOUNT_POINT
dd if=/dev/zero of=$DISK_IMAGE bs=1024 count=20484
./mkfs.vvsfs mydisk.img 

# Mount the filesystem
echo "Mounting vvsfs filesystem to $MOUNT_POINT..."
sudo mount -o loop -t vvsfs $DISK_IMAGE $MOUNT_POINT

echo "Done!"
