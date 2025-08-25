#make
make

#install mode
sudo insmod vvsfs.ko

#creat image
dd if=/dev/zero of=mydisk.img bs=1024 count=20484
./mkfs.vvsfs mydisk.img 

#creat disk dir
sudo mkdir testdir

#mount disk
sudo mount -o loop -t vvsfs mydisk.img testdir

