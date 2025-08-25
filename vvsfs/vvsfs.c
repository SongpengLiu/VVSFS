/*
 * The Very Very Simple File System (vvsfs)
 * Eric McCreath 2006, 2008, 2010, 2020, 2023 - GPL
 * (based on the simplistic RAM filesystem McCreath 2001)
 *
 * Alwen Tiu, 2023. Added various improvements to allow multiple data blocks, bitmaps,
 * and using address space operations to simplify read/write.
 */


#include <linux/module.h>
#include <linux/fs.h>
#include <linux/proc_fs.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/init.h>
#include <linux/statfs.h>
#include <linux/blkdev.h>
#include <linux/buffer_head.h>
#include <linux/kernel.h>
#include <linux/version.h>
#include <linux/mpage.h>
#include <asm/uaccess.h>
#include <linux/time.h>    // For struct timespec64

#include "vvsfs.h"

#define DEBUG 1

// inode cache -- this is used to attach vvsfs specific inode
// data to the vfs inode
static struct kmem_cache * vvsfs_inode_cache;

static struct address_space_operations vvsfs_as_operations;
static struct inode_operations vvsfs_file_inode_operations;
static struct file_operations vvsfs_file_operations;
static struct inode_operations vvsfs_dir_inode_operations;
static struct file_operations vvsfs_dir_operations;
static struct super_operations vvsfs_ops;

struct inode *vvsfs_iget(struct super_block *sb, unsigned long ino);

/***********************************************************************
 * @name  vvsfs_init_indirect_block - initialize the indirect data block
 * @param sb: the superblock
 * @param indirect_block_num: the block number of the indirect block
 * @brief This function is a helper function for vvsfs_file_get_block, it initializes a indirect block and sets all pointers to 0
***********************************************************************/
static int vvsfs_init_indirect_block(struct super_block *sb, uint32_t indirect_block_num) {
    struct buffer_head *bh;
    uint32_t *indirect_block;
    int i;

    if (DEBUG) printk("vvsfs - init_indirect_block\n");

    bh = sb_bread(sb, indirect_block_num);
    if (!bh)
        return -EIO;

    indirect_block = (uint32_t *)bh->b_data;
    // Initialize all pointers to 0
    for (i = 0; i < VVSFS_MAX_INDIRECT_POINTERS; i++) {
        indirect_block[i] = 0;
    }

    mark_buffer_dirty(bh);
    brelse(bh);

    if (DEBUG) printk("vvsfs - init_indirect_block - done\n");
    return 0;
}

/***********************************************************************
 * @name  vvsfs_file_get_block
 * @param inode: inode of the file
 * @param iblock: the block number
 * @param bh: the buffer to load the disk block
 * @param create: allocate a block on disk if it's not already allocated
 * @brief This function translates a read operation for the "iblock"-th block in a file to the actual read operation on disk.
***********************************************************************/
static int vvsfs_file_get_block(struct inode *inode,
                                   sector_t iblock,
                                   struct buffer_head *bh,
                                   int create)
{
    struct super_block *sb = inode->i_sb;
    struct vvsfs_sb_info *sbi = sb->s_fs_info;
    struct vvsfs_inode_info *vi = VVSFS_I(inode);
    struct buffer_head *indirect_bh;
    uint32_t *indirect_block;
    uint32_t dno, bno, indirect_block_no;
    int ret;

    if(DEBUG) printk("vvsfs - file_get_block");
    if(DEBUG) printk("vvsfs_file_get_block - iblock: %Ld", iblock);

    if(iblock >= (VVSFS_N_BLOCKS + VVSFS_MAX_INDIRECT_POINTERS))
        return -EFBIG;

    if (iblock < VVSFS_N_DIRECT_BLOCKS) {
        // direct block
        if (DEBUG) printk("vvsfs_file_get_block - direct block");
        if(iblock >= vi->i_db_count) {
            if(!create)
                return 0;

            dno = vvsfs_reserve_data_block(sbi->dmap);
            if(dno == 0)
                return -ENOSPC;

            vi->i_data[iblock] = dno;
            vi->i_db_count++;
            bno = vvsfs_get_data_block(dno);
        } else {
            bno = vvsfs_get_data_block(vi->i_data[iblock]);
        }
    } else {
        // indirect block
        // Calculate the index within the indirect block
        uint32_t indirect_index = iblock - VVSFS_N_DIRECT_BLOCKS;
        if (DEBUG) printk("vvsfs_file_get_block - indirect_index: %d", indirect_index);

        // Check if the indirect block exists
        if (vi->i_data[VVSFS_INDIRECT_BLOCK_INDEX] == 0) {
            if (!create) {
                printk("vvsfs_file_get_block - No block allocated and no creation requested\n");
                return 0;
            }

            // Need to allocate the indirect block
            indirect_block_no = vvsfs_reserve_data_block(sbi->dmap);
            if (indirect_block_no == 0){
                printk("vvsfs_file_get_block - No space left\n");
                return -ENOSPC;
            }

            vi->i_data[VVSFS_INDIRECT_BLOCK_INDEX] = indirect_block_no;

            // Initialize the new indirect block
            ret = vvsfs_init_indirect_block(sb, vvsfs_get_data_block(indirect_block_no));
            if (ret < 0) {
                printk("Failed to initialize new indirect block\n");
                return ret;
            }
        } else {
            indirect_block_no = vi->i_data[VVSFS_INDIRECT_BLOCK_INDEX];
        }

        if (DEBUG) printk("vvsfs_file_get_block - indirect_block_no: %d", indirect_block_no);

        indirect_bh = sb_bread(sb, vvsfs_get_data_block(indirect_block_no));
        if (!indirect_bh)
            return -EIO;

        indirect_block = (uint32_t *)indirect_bh->b_data;

        // Check if the pointer is already allocated within the indirect block
        if (indirect_block[indirect_index] == 0) {
            if (!create) {
                brelse(indirect_bh);
                return 0;
            }

            // Allocate a block for the data
            dno = vvsfs_reserve_data_block(sbi->dmap);
            if (dno == 0) {
                brelse(indirect_bh);
                return -ENOSPC;
            }

            // Update the indirect block with the new block number
            indirect_block[indirect_index] = dno;
            mark_buffer_dirty(indirect_bh);
        } else {
            dno = indirect_block[indirect_index];
        }

        brelse(indirect_bh);
        bno = vvsfs_get_data_block(dno);
    }
    map_bh(bh, sb, bno);
    return 0;
}

/***********************************************************************
 * @name  vvsfs_readpage
 * @param file: the file operation struct
 * @param page: the page operation struct
 * @brief Address pace operation read a page.
***********************************************************************/
static int vvsfs_readpage(struct file *file, struct page *page)
{
    if(DEBUG) printk("vvsfs - readpage");
    return mpage_readpage(page, vvsfs_file_get_block);
}

/***********************************************************************
 * @name  vvsfs_writepage
 * @param wbc: the writeback_control struct
 * @param page: the page operation struct
 * @brief Address pace operation write a page.
***********************************************************************/
static int vvsfs_writepage(struct page *page, struct writeback_control *wbc)
{
    if(DEBUG) printk("vvsfs - writepage");

    return block_write_full_page(page, vvsfs_file_get_block, wbc);
}

/***********************************************************************
 * @name  vvsfs_write_begin
 * @param file: the file operation struct
 * @param mapping: the address space
 * @param pos: the writing position
 * @param len: the writing length
 * @param flags: the writing flags
 * @param pagep: the page operation struct
 * @param fsdata: the file system data
 * @brief Operation to prepare write a block
***********************************************************************/
static int vvsfs_write_begin(struct file *file,
                                struct address_space *mapping,
                                loff_t pos,
                                unsigned int len,
                                unsigned int flags,
                                struct page **pagep,
                                void **fsdata)
{
    printk("vvsfs - write_begin");

    if (pos + len > VVSFS_MAXFILESIZE)
        return -ENOSPC;

    return block_write_begin(mapping, pos, len, flags, pagep,
                            vvsfs_file_get_block);
}

/***********************************************************************
 * @name  vvsfs_write_end
 * @param file: the file operation struct
 * @param mapping: the address space
 * @param pos: the writing position
 * @param len: the writing length
 * @param copied: the copied flag
 * @param page: the page operation struct
 * @param fsdata: the file system data
 * @brief Operation after ending a block writing
***********************************************************************/
static int vvsfs_write_end(struct file *file,
                              struct address_space *mapping,
                              loff_t pos,
                              unsigned int len,
                              unsigned int copied,
                              struct page *page,
                              void *fsdata)
{
    struct inode *inode = file->f_inode;
    struct vvsfs_inode_info *vi = VVSFS_I(inode);
    int ret;

    printk("vvsfs - write_end");

    ret = generic_write_end(file, mapping, pos, len, copied, page, fsdata);
    if (ret < len) {
        printk("wrote less than requested.");
        return ret;
    }

    /* Update inode metadata */
    inode->i_blocks = vi->i_db_count * VVSFS_BLOCKSIZE/VVSFS_SECTORSIZE;
    inode->i_mtime = inode->i_ctime = current_time(inode);
    inode->i_atime = inode->i_mtime; // needed?
    mark_inode_dirty(inode);
    mark_inode_dirty(inode);

    return ret;
}

static struct address_space_operations vvsfs_as_operations = {
    readpage: vvsfs_readpage,
    writepage: vvsfs_writepage,
    write_begin: vvsfs_write_begin,
    write_end: vvsfs_write_end,
};

/***********************************************************************
 * @name  vvsfs_readdir
 * @param filp: the file operation struct
 * @param ctx: the directory context struct
 * @brief reads a directory and places the result using filldir
***********************************************************************/
static int vvsfs_readdir(struct file *filp, struct dir_context *ctx)
{
    struct inode *dir;
    struct vvsfs_inode_info *vi;
    struct super_block * sb;
    int num_dirs;
    struct vvsfs_dir_entry *dent;
    int i;
    struct buffer_head * bh;
    char * data;

    if (DEBUG) printk("vvsfs - readdir\n");

    // get the directory inode from file
    dir = file_inode(filp);

    // get the vvsfs specific inode information from dir inode
    vi = VVSFS_I(dir);

    // calculate the number of entries in the directory
    num_dirs = dir->i_size / VVSFS_DENTRYSIZE;

    // get the superblock object from the inode; we'll need this
    // for reading/writing to disk blocks
    sb = dir->i_sb;

    if (DEBUG) printk("Number of entries %d fpos %Ld\n", num_dirs, filp->f_pos);

    // Read all directory entries from disk to memory, and "emit" those entries
    // to dentry cache.

    data = kzalloc(vi->i_db_count * VVSFS_BLOCKSIZE, GFP_KERNEL);
    if(!data) return -ENOMEM;

    for(i=0; i < vi->i_db_count; ++i)
    {
        printk("readdir - reading dno: %d, disk block: %d",
            vi->i_data[i],
            vvsfs_get_data_block(vi->i_data[i]));
        bh = sb_bread(sb, vvsfs_get_data_block(vi->i_data[i]));
        if(!bh) {
            kfree(data);
            return -EIO;
        }
        memcpy(data+i*VVSFS_BLOCKSIZE, bh->b_data, VVSFS_BLOCKSIZE);
        brelse(bh);
    }

    for(i=0; i < num_dirs && filp->f_pos < dir->i_size; ++i)
    {
        dent = (struct vvsfs_dir_entry *) (data + i*VVSFS_DENTRYSIZE);
        if(!dir_emit(ctx, dent->name, strnlen(dent->name, VVSFS_MAXNAME),
            dent->inode_number, DT_UNKNOWN))
        {
                if(DEBUG) printk("vvsfs -- readdir - failed dir_emit");
                break;
        }
        ctx->pos += VVSFS_DENTRYSIZE;
    }
    kfree(data);

    // modify access time
    dir->i_atime = current_time(dir);

    if(DEBUG) printk("vvsfs - readdir - done");

    return 0;


}

/***********************************************************************
 * @name  vvsfs_lookup
 * @param dir: the directory inode
 * @param dentry: the directory entry  struct
 * @param flags: the flags
 * @brief lookup file/directory name in a directory. It basically attaches the inode of the file to the directory entry.
***********************************************************************/
static struct dentry *vvsfs_lookup(struct inode *dir,
                                   struct dentry *dentry,
                                   unsigned int flags)
{
    int num_dirs;
    int i;
    struct vvsfs_inode_info *vi;
    struct inode *inode = NULL;
    struct vvsfs_dir_entry *dent;
    struct buffer_head *bh;
    struct super_block *sb;
    char * data;

    if (DEBUG) printk("vvsfs - lookup\n");

    sb = dir->i_sb;

    vi = VVSFS_I(dir);
    num_dirs = dir->i_size/VVSFS_DENTRYSIZE;

    data = kzalloc(vi->i_db_count * VVSFS_BLOCKSIZE, GFP_KERNEL);
    if(!data) return ERR_PTR(-ENOMEM);

    for(i=0; i < vi->i_db_count; ++i)
    {
        printk("lookup - reading dno: %d, disk block: %d",
            vi->i_data[i],
            vvsfs_get_data_block(vi->i_data[i]));

        bh = sb_bread(sb, vvsfs_get_data_block(vi->i_data[i]));
        if(!bh) {
            kfree(data);
            return ERR_PTR(-EIO);
        }
        memcpy(data+i*VVSFS_BLOCKSIZE, bh->b_data, VVSFS_BLOCKSIZE);
        brelse(bh);
    }

    for(i=0; i < num_dirs; ++i)
    {
        dent = (struct vvsfs_dir_entry *) (data + i*VVSFS_DENTRYSIZE);

        if ((strlen(dent->name) == dentry->d_name.len) &&
            strncmp(dent->name,dentry->d_name.name,dentry->d_name.len) == 0) {
            inode = vvsfs_iget(dir->i_sb, dent->inode_number);
            if(!inode)
            {
                return ERR_PTR(-EACCES);
            }
            d_add(dentry, inode);
            break;
        }
    }
    kfree(data);
    return NULL;

}

/***********************************************************************
 * @name  vvsfs_new_inode
 * @param dir: the inode of the parent directory where the new inode is supposed to be attached
 * @param mode: the mode information of the new inode
 * @param flags: the flags
 * @brief find and construct a new inode
***********************************************************************/
struct inode * vvsfs_new_inode(const struct inode * dir, umode_t mode)
{
    struct vvsfs_inode_info * inode_info;
    struct super_block * sb;
    struct vvsfs_sb_info * sbi;
    struct inode * inode;
    unsigned long dno, ino;
    int i;

    if (DEBUG) printk("vvsfs - new inode\n");

    // get the filesystem specific info for the super block. The sbi object contains
    // the inode bitmap.
    sb = dir->i_sb;
    sbi = sb->s_fs_info;

    /*
        Find a spare inode in the vvsfs.
        The vvsfs_reserve_inode_block() will attempt to find the first free inode
        and allocates it, and returns the inode number.
        Note that the inode number is *not* the same as the disk block address on disk.
    */
    ino = vvsfs_reserve_inode_block(sbi->imap);
    if(BAD_INO(ino)) return ERR_PTR(-ENOSPC);

    /*
        Find a spare data block.
        By default, a new data block is reserved for the new inode.
        This is probably a bit wasteful if the file/directory does not need it
        immediately.
        The `dno` here represents a data block position within the data bitmap
        so it's not the actual disk block location.
     */
    dno = vvsfs_reserve_data_block(sbi->dmap);
    if(dno == 0) {
        vvsfs_free_inode_block(sbi->imap, ino); // if we failed to allocate data block, release the inode block.
                                                // and return an error code.
        return ERR_PTR(-ENOSPC);
    }

    /* create a new VFS (in memory) inode */
    inode = new_inode(sb);
    if (!inode) {
        // if failed, release the inode/data blocks so they can be reused.
        vvsfs_free_inode_block(sbi->imap, ino);
        vvsfs_free_data_block(sbi->dmap, dno);
        return ERR_PTR(-ENOMEM);
    }

    // fill in various information for the VFS inode.
    inode_init_owner(&init_user_ns, inode, dir, mode);
    inode->i_ino = ino;
    inode->i_ctime = inode->i_mtime = inode->i_atime = current_time(inode);
    inode->i_mode = mode;
    inode->i_size = 0;
    inode->i_blocks = (VVSFS_BLOCKSIZE/VVSFS_SECTORSIZE);
    // increment the link counter. This basically increments inode->i_nlink,
    // but that member cannot be modified directly. Use instead set_nlink to set it
    // to a specific value.
    set_nlink(inode,1);

    // check if the inode is for a directory, using the macro S_ISDIR
    if(S_ISDIR(mode)) {
        inode->i_op = &vvsfs_dir_inode_operations;
        inode->i_fop = &vvsfs_dir_operations;
    }
    else {
        inode->i_op = &vvsfs_file_inode_operations;
        inode->i_fop = &vvsfs_file_operations;
        // if the inode is a file, set the address space operations
        inode->i_mapping->a_ops = &vvsfs_as_operations;
    }

    /*
        Now fill in the filesystem specific information.
        This is done by first obtaining the vvsfs_inode_info struct from
        the VFS inode using the VVSFS_I macro.
     */
    inode_info = VVSFS_I(inode);
    inode_info->i_db_count = 1;
    inode_info->i_data[0] = dno;
    for(i=1; i < VVSFS_N_BLOCKS; ++i)
        inode_info->i_data[i] = 0;

    // Make sure you hash the inode, so that VFS can keep track of its "dirty" status
    // and writes it to disk if needed.
    insert_inode_hash(inode);

    // Mark the inode as "dirty". This will inform the VFS that this inode needs to be
    // written to disk. The procedure for writing to disk is implemented in vvsfs_write_inode()
    // (as part of the "super" operations).
    mark_inode_dirty(inode);


    if(DEBUG) printk("vvsfs - new_inode - done");
    return inode;
}

/***********************************************************************
 * @name  vvsfs_add_new_entry
 * @param dir: the parent dir inode
 * @param dentry: the directory entry  struct
 * @param inode: the inode struct
 * @brief adds a new entry to the list of directory entries in the parent directory.
***********************************************************************/
static int vvsfs_add_new_entry(struct inode *dir, struct dentry *dentry, struct inode * inode)
{
    struct vvsfs_inode_info *dir_info = VVSFS_I(dir);
    struct super_block *sb = dir->i_sb;
    struct vvsfs_sb_info *sbi = sb->s_fs_info;
    struct vvsfs_dir_entry * dent;
    struct buffer_head *bh;
    int num_dirs;
    uint32_t d_pos, d_off, dno, newblock;

    // calculate the number of entries from the i_size of the directory's inode.
    num_dirs = dir->i_size/VVSFS_DENTRYSIZE;
    if(num_dirs >= VVSFS_MAX_DENTRIES) return -ENOSPC;

    // Calculate the position of the new entry within the data blocks
    d_pos = num_dirs/VVSFS_N_DENTRY_PER_BLOCK;
    d_off = num_dirs % VVSFS_N_DENTRY_PER_BLOCK;

    /* If the block is not yet allocated, allocate it. */
    if(d_pos >= dir_info->i_db_count)
    {
        printk("vvsfs - create - add new data block for directory entry");
        newblock = vvsfs_reserve_data_block(sbi->dmap);
        if(newblock == 0) return -ENOSPC;
        dir_info->i_data[d_pos] = newblock;
        dir_info->i_db_count++;
    }

    /* Update the on-disk structure */

    dno = dir_info->i_data[d_pos];
    printk("vvsfs - add_new_entry - reading dno: %d, d_pos: %d, block: %d", dno, d_pos,
        vvsfs_get_data_block(dno));

    // Note that the i_data contains the data block position within the data bitmap,
    // This needs to be converted to actual disk block position if you want to read it,
    // using vvsfs_get_data_block().
    bh = sb_bread(sb, vvsfs_get_data_block(dno));
    if(!bh) return -ENOMEM;
    dent = (struct vvsfs_dir_entry *) (bh->b_data + d_off * VVSFS_DENTRYSIZE);
    strncpy(dent->name, dentry->d_name.name,dentry->d_name.len);
    dent->name[dentry->d_name.len] = '\0';
    dent->inode_number = inode->i_ino;
    mark_buffer_dirty(bh);
    sync_dirty_buffer(bh);
    brelse(bh);

    if(DEBUG)
        printk("vvsfs - add_new_entry - directory entry (%s, %d) added to block %d",
                dent->name, dent->inode_number, vvsfs_get_data_block(dir_info->i_data[d_pos]));

    dir->i_size = (num_dirs + 1) * VVSFS_DENTRYSIZE;
    dir->i_blocks = dir_info->i_db_count * (VVSFS_BLOCKSIZE/VVSFS_SECTORSIZE);
    mark_inode_dirty(dir);
    return 0;
}

/***********************************************************************
 * @name  vvsfs_create
 * @param user_namespace: the namespace
 * @param dir: the parent dir inode
 * @param dentry: the directory entry  struct
 * @param mode: the mode information of the new inode
 * @brief create a new file/directory
***********************************************************************/
static int vvsfs_create(struct user_namespace *namespace,
                        struct inode *dir,
                        struct dentry* dentry,
                        umode_t mode,
                        bool excl)
{
    struct vvsfs_inode_info * dir_info;
    int ret;
    struct buffer_head *bh;
    struct inode * inode;

    if (DEBUG) printk("vvsfs - create : %s\n",dentry->d_name.name);

    if (dentry->d_name.len > VVSFS_MAXNAME)
    {
        printk("vvsfs - create - file name too long");
        return -ENAMETOOLONG;
    }

    dir_info = VVSFS_I(dir);
    if(!dir_info) {
        printk("vvsfs - create - vi_dir null!");
        return -EINVAL;
    }

    // create a new inode for the new file/directory
    inode = vvsfs_new_inode(dir, mode);
    if (IS_ERR(inode)) {
        printk("vvsfs - create - new_inode error!");
        brelse(bh);
        return -ENOSPC;
    }

    // add the file/directory to the parent directory's list
    // of entries -- on disk.
    ret = vvsfs_add_new_entry(dir, dentry, inode);
    if(ret != 0)
    {
        return ret;
    }

    // attach the new inode object to the VFS directory entry object.
    d_instantiate(dentry, inode);

    printk("File created %ld\n",inode->i_ino);
    return 0;

}

/***********************************************************************
 * @name  vvsfs_mkdir
 * @param user_namespace: the namespace
 * @param dir: the parent dir inode
 * @param dentry: the directory entry  struct
 * @param mode: the mode information of the new inode
 * @brief calls vvsfs_create to create a new directory
***********************************************************************/
static int vvsfs_mkdir(struct user_namespace *namespace,
                       struct inode *dir,
                       struct dentry *dentry,
                       umode_t mode)
{
    return vvsfs_create(namespace, dir, dentry, mode | S_IFDIR, 0);
}

/***********************************************************************
 * @name  vvsfs_find_entry
 * @param dir: The inode of the directory to search
 * @param dentry: The dentry of the entry to find
 * @param d_pos: The position of the entry in the directory
 * @param d_off: The offset of the entry in the block
 * @brief returns the dentry and its position and offset
***********************************************************************/
static struct vvsfs_dir_entry* vvsfs_find_entry(struct inode *dir,
                                                    struct dentry *dentry,
                                                    int *d_pos, int *d_off) {
    struct super_block *sb = dir->i_sb;
    struct vvsfs_inode_info *dir_info= VVSFS_I(dir);
    struct vvsfs_dir_entry *dent;
    struct inode *inode = NULL;
    struct buffer_head *bh;
    char *data;
    int num_dirs, i;

    if (DEBUG) printk("vvsfs - vvsfs_find_entry\n");

    num_dirs = dir->i_size/VVSFS_DENTRYSIZE;

    data = kzalloc(dir_info->i_db_count * VVSFS_BLOCKSIZE, GFP_KERNEL);
    if(!data) return ERR_PTR(-ENOMEM);

    // Read all directory entries from disk to memory
    for(i=0; i < dir_info->i_db_count; i++)
    {
        if (DEBUG) printk("vvsfs_find_entry - reading dno: %d, disk block: %d",
            dir_info->i_data[i],
            vvsfs_get_data_block(dir_info->i_data[i]));

        bh = sb_bread(sb, vvsfs_get_data_block(dir_info->i_data[i]));
        if(!bh) {
            kfree(data);
            return ERR_PTR(-EIO);
        }
        memcpy(data+i*VVSFS_BLOCKSIZE, bh->b_data, VVSFS_BLOCKSIZE);
        brelse(bh);
    }

    // Search for the entry in the directory
    for(i=0; i < num_dirs; ++i)
    {
        dent = (struct vvsfs_dir_entry *) (data + i*VVSFS_DENTRYSIZE);

        if ((strlen(dent->name) == dentry->d_name.len) &&
            strncmp(dent->name,dentry->d_name.name,dentry->d_name.len) == 0) {
            inode = vvsfs_iget(dir->i_sb, dent->inode_number);
            if(!inode)
            {
                return ERR_PTR(-EACCES);
            }
            // Return the position, offset of the entry
            *d_pos = i / VVSFS_N_DENTRY_PER_BLOCK;
            *d_off = i % VVSFS_N_DENTRY_PER_BLOCK;
            return dent;
        }
    }
    kfree(data);
    return NULL;
}

/***********************************************************************
 * @name  vvsfs_delete_entry
 * @param dir: The inode of the directory containing the entry
 * @param dentry: The dentry of the entry to delete
 * @param d_pos: The position of the entry in the directory
 * @param d_off: The offset of the entry in the block
 * @brief delete the entry while not free the blocks
***********************************************************************/
static int vvsfs_delete_entry(struct inode *dir,
                                struct dentry *dentry,
                                int d_pos, int d_off) {
    struct super_block *sb = dir->i_sb;
    struct vvsfs_sb_info *sbi = sb->s_fs_info;
    struct vvsfs_inode_info *dir_info = VVSFS_I(dir);
    struct vvsfs_dir_entry *next_dent;
    struct buffer_head *bh;
    int dno, i, num_dirs;
    char * data;

    if (DEBUG) printk("vvsfs - vvsfs_delete_entry\n");

    if (!dir_info) {
        printk("Invalid directory info\n");
        return -EINVAL;
    }

    num_dirs = dir->i_size/VVSFS_DENTRYSIZE;

    if (DEBUG) printk("vvsfs_delete_entry - d_pos: %d, d_off: %d\n", d_pos, d_off);

    // Update the on-disk structure
    dno = dir_info->i_data[d_pos];
    if (DEBUG) printk("vvsfs_delete_entry - reading dno: %d, d_pos: %d, block: %d", dno, d_pos,
            vvsfs_get_data_block(dno));

    bh = sb_bread(sb, vvsfs_get_data_block(dno));
    if (!bh) {
        if (DEBUG) printk("vvsfs_delete_entry - I/O error\n");
        return -EIO;
    }

    data = (char *)bh->b_data;

    // Shift all subsequent entries up by one position to overwrite the removed entry.
    for (i = d_off; i < num_dirs - 1; i++) {
        next_dent = (struct vvsfs_dir_entry *)(data+(i+1) * VVSFS_DENTRYSIZE);
        memcpy(data + i*VVSFS_DENTRYSIZE, next_dent, VVSFS_DENTRYSIZE);
    }

    // Zero out the last directory entry.
    memset(data + (VVSFS_N_DENTRY_PER_BLOCK - 1) * VVSFS_DENTRYSIZE, 0, VVSFS_DENTRYSIZE);
    mark_buffer_dirty(bh);
    sync_dirty_buffer(bh);
    brelse(bh);

    // Free the data block if it is empty
    if (d_off == 0 && num_dirs % VVSFS_N_DENTRY_PER_BLOCK == 1) {
        vvsfs_free_data_block(sbi->dmap, dir_info->i_data[d_pos]);
        dir_info->i_data[d_pos] = 0;
        dir_info->i_db_count--;
    }

    dir->i_size -= VVSFS_DENTRYSIZE;
    dir->i_blocks = dir_info->i_db_count * (VVSFS_BLOCKSIZE/VVSFS_SECTORSIZE);

    mark_inode_dirty(dir);

    return 0;
}

/***********************************************************************
 * @name  vvsfs_unlink
 * @param dir: The inode of the directory containing the file
 * @param dentry: The dentry of the entry to delete
 * @brief delete a file
***********************************************************************/
static int vvsfs_unlink(struct inode *dir, struct dentry *dentry)
{
    struct super_block *sb = dir->i_sb;
    struct vvsfs_inode_info *dir_info = VVSFS_I(dir);
    struct vvsfs_sb_info *sbi = sb->s_fs_info;
    struct vvsfs_dir_entry *dent;
    struct inode *inode = dentry->d_inode;
    struct vvsfs_inode_info *file_inode_info = VVSFS_I(inode);
    int d_pos, d_off, err, i;

    if (DEBUG) printk("vvsfs - unlink\n");
    if (DEBUG) printk("vvsfs_unlink -idbcount: %d\n", dir_info->i_db_count);

    // Locate the directory entry corresponding to the file to be removed.
    dent = vvsfs_find_entry(dir, dentry, &d_pos, &d_off);
    if (!dent) {
        return -ENOENT;
    }

    if (DEBUG) {
        printk("vvsfs_unlink - locate the entry: %s\n", dent->name);
        printk("vvsfs_unlink - d_pos: %d, d_off: %d\n", d_pos, d_off);
    }

    // Update the directory's inode to reflect the removal of the entry.
    err = vvsfs_delete_entry(dir, dentry, d_pos, d_off);
    if (err) {
        printk("vvsfs_unlink - Error deleting directory entry\n");
        return err;
    }

    // Free direct blocks
    for (i = 0; i < VVSFS_N_DIRECT_BLOCKS; i++) {
        // if (BUDEG) printk("vvsfs_unlink - direct blocks[%d]\n", i);
        if (file_inode_info->i_data[i] != 0) { 
            vvsfs_free_data_block(sbi->dmap, file_inode_info->i_data[i]);
            file_inode_info->i_data[i] = 0; 
        }
    }

    // Free indirect block
    if (file_inode_info->i_data[VVSFS_INDIRECT_BLOCK_INDEX] != 0) {
        uint32_t indirect_block_no = file_inode_info->i_data[VVSFS_INDIRECT_BLOCK_INDEX];
        struct buffer_head *indirect_bh;
        uint32_t *indirect_block;

        indirect_bh = sb_bread(inode->i_sb, vvsfs_get_data_block(indirect_block_no));
        if (!indirect_bh) {
            printk("vvsfs_unlink - I/O error\n");
            return -EIO;
        }

        indirect_block = (uint32_t *)indirect_bh->b_data;

        for (i = 0; i < VVSFS_MAX_INDIRECT_POINTERS; i++) {
            // if (DEBUG) printk("vvsfs_unlink - indirect_block[%d]\n", i, indirect_block[i]);
            if (indirect_block[i] != 0) {
                vvsfs_free_data_block(sbi->dmap, indirect_block[i]);
                indirect_block[i] = 0;
            }
        }

        brelse(indirect_bh);

        // free the indirect block itself
        vvsfs_free_data_block(sbi->dmap, indirect_block_no);
        file_inode_info->i_data[VVSFS_INDIRECT_BLOCK_INDEX] = 0; // Clear the pointer in the inode
    }

    if (DEBUG) {
        printk("vvsfs_unlink - Update the directory's inode\n");
        printk("vvsfs_unlink: File inode i_db_count: %d\n", dir_info->i_db_count);
    }

    vvsfs_free_inode_block(sbi->imap, dentry->d_inode->i_ino);
    vvsfs_free_data_block(sbi->dmap, VVSFS_I(dentry->d_inode)->i_data[0]);

    // Decrease the link count of inodes
    inode->i_ctime = current_time(inode);
    inode_dec_link_count(inode);
    mark_inode_dirty(inode);

    if (DEBUG) printk("vvsfs_unlink - Done\n");
    return 0;
}

/***********************************************************************
 * @name  vvsfs_rmdir
 * @param dir: The inode of the directory containing the directory to delete
 * @param dentry: The dentry of the directory to delete
 * @brief calls vvsfs_unlink to delete a directory
***********************************************************************/
static int vvsfs_rmdir(struct inode *dir, struct dentry *dentry)
{
    struct vvsfs_inode_info *dir_info;
    int num_dirs;

    if (DEBUG) printk("vvsfs - vvsfs_rmdir\n");

    dir_info = VVSFS_I(dir);
    num_dirs = dir->i_size/VVSFS_DENTRYSIZE;

    if (DEBUG) printk("vvsfs_rmdir - num of dirs: %d\n", num_dirs);

    // Check if the directory is empty
    if(num_dirs > 1)
        return -ENOTEMPTY;

    return vvsfs_unlink(dir, dentry);
}

/***********************************************************************
 * @name  vvsfs_rename
 * @param old_dir: inode of the directory where the item currently resides
 * @param old_dentry: details of the item in its current location
 * @param new_dir: inode of the directory where the item is expected to move
 * @param new_dentry: details for the item in its new location
 * @brief rename a file
***********************************************************************/
static int vvsfs_rename(struct user_namespace *namespace,
                        struct inode *old_inode,
                        struct dentry *old_de,
                        struct inode *new_inode,
                        struct dentry *new_de,
                        unsigned int flags)
{
    struct vvsfs_inode_info *old_inode_info = VVSFS_I(old_inode);
    struct vvsfs_dir_entry *old_entry, *existing_entry;
    int old_d_pos, old_d_off, new_d_pos, new_d_off, err;

    if (DEBUG) printk("vvsfs_rename - renaming %s \n", old_de->d_name.name);

    // Check if the old file exists
    if (!old_inode_info) {
        printk("vvsfs_rename - old file doesn't exists\n");
        return -ENOENT;
    }

    // Check if the new name is too long
    if (new_de->d_name.len > VVSFS_MAXNAME)
    {
        printk("vvsfs_rename - file name too long");
        return -ENAMETOOLONG;
    }

    // Look up the source directory entry
    old_entry = vvsfs_find_entry(old_inode, old_de, &old_d_pos, &old_d_off);
    if (!old_entry) {
        printk("vvsfs_rename - Source entry not found");
        return -ENOENT;
    }

    if (DEBUG) printk("vvsfs_rename - get the old entry\n");

    // Check if the target entry already exists
    existing_entry = vvsfs_find_entry(new_inode, new_de, &new_d_pos, &new_d_off);
    if (existing_entry) {
        printk("vvsfs_rename - Target entry already exists");
        return -EEXIST;
    }

    if (DEBUG) printk("vvsfs_rename - get the new entry\n");

    // add the old inode to the new directory entry
    err = vvsfs_add_new_entry(new_inode, new_de, old_inode);
    if (err) {
        printk("vvsfs_rename - failed to add new entry\n");
        return err;
    }

    if (DEBUG) printk("vvsfs_rename - add the new entry\n");

    // Remove the old directory entry
    old_inode->i_ctime = current_time(old_inode);
	mark_inode_dirty(old_inode);

    err = vvsfs_delete_entry(old_inode, old_de, old_d_pos, old_d_off);
    if (err) {
        printk("vvsfs_rename - failed to delete old entry\n");
        return err;
    }

    if (DEBUG) printk("vvsfs_rename - remove the old entry\n");

    // Update metadata, timestamps
    new_inode->i_ctime = current_time(new_inode);
    new_inode->i_mtime = current_time(new_inode);
    new_inode->i_atime = current_time(new_inode);
    mark_inode_dirty(new_inode);

    if (DEBUG) printk("vvsfs_rename - done\n");

    return 0;
}


// File operations; leave as is. We are using the generic VFS implementations
// to take care of read/write/seek/fsync. The read/write operations rely on the
// address space operations, so there's no need to modify these.
static struct file_operations vvsfs_file_operations =
{
    llseek: generic_file_llseek,
    fsync:  generic_file_fsync,
    read_iter: generic_file_read_iter,
    write_iter:  generic_file_write_iter,
};

static struct inode_operations vvsfs_file_inode_operations = {
    // .setattr = vvsfs_setattr,
};

static struct file_operations vvsfs_dir_operations =
{
    .llseek  = generic_file_llseek,
    .read    = generic_read_dir,
    .iterate = vvsfs_readdir,
    .fsync   = generic_file_fsync,
};

static struct inode_operations vvsfs_dir_inode_operations = {
    create: vvsfs_create,
    lookup: vvsfs_lookup,
    unlink: vvsfs_unlink,
    mkdir:  vvsfs_mkdir,
    rmdir:  vvsfs_rmdir,
    rename: vvsfs_rename,
};

/***********************************************************************
 * @name  vvsfs_write_inode
 * @param inode: the inode struct
 * @param wbc: the writeback_control struct
 * @brief implements the super operation for writing a 'dirty' inode to disk
***********************************************************************/
static int vvsfs_write_inode(struct inode *inode,  struct writeback_control *wbc)
{
    struct super_block *sb;
    struct vvsfs_inode *disk_inode;
    struct vvsfs_inode_info *inode_info;
    struct buffer_head *bh;
    struct vvsfs_sb_info * sbi;
    uint32_t inode_block, inode_offset;
    int i;

    if (DEBUG) printk("vvsfs - write_inode");

    // get the vvsfs_inode_info associated with this (VFS) inode from cache.
    inode_info = VVSFS_I(inode);

    sb = inode->i_sb;
    sbi= sb->s_fs_info;
    inode_block = vvsfs_get_inode_block(inode->i_ino);
    inode_offset = vvsfs_get_inode_offset(inode->i_ino);

    printk("vvsfs - write_inode - ino: %ld, block: %d, offset: %d", inode->i_ino, inode_block, inode_offset);
    bh = sb_bread(sb,inode_block);
    if(!bh) return -EIO;

    disk_inode = (struct vvsfs_inode *)((uint8_t *) bh->b_data + inode_offset);
    disk_inode->i_mode = inode->i_mode;
    disk_inode->i_size = inode->i_size;
    disk_inode->i_data_blocks_count = inode_info->i_db_count;
    disk_inode->i_links_count = inode->i_nlink;
    memcpy(disk_inode->password,sbi->password, VVSFS_MAX_PASSWORD_LENGTH);
    for(i=0; i < VVSFS_N_BLOCKS ; ++i)
        disk_inode->i_block[i] = inode_info->i_data[i];

    // TODO: if you have additional data added to the on-disk inode structure, you need
    // inode_info->i_ctime = inode_info->i_mtime = inode_info->i_atime = current_time(inode);
    disk_inode->i_ctime = inode->i_ctime.tv_sec;
    disk_inode->i_mtime = inode->i_mtime.tv_sec;
    disk_inode->i_atime = inode->i_atime.tv_sec;
    disk_inode->i_uid = i_uid_read(inode);
    disk_inode->i_gid = i_gid_read(inode);// update time

    mark_buffer_dirty(bh);
    sync_dirty_buffer(bh);
    brelse(bh);

    if (DEBUG) printk("vvsfs - write_inode done: %ld\n", inode->i_ino);
    return 0;

}

/***********************************************************************
 * @name  vvsfs_init_inode_cache
 * @brief initiate the inode cache
***********************************************************************/
int vvsfs_init_inode_cache(void)
{
    if (DEBUG) printk("vvsfs - init inode cache ");

    vvsfs_inode_cache =  kmem_cache_create(
        "vvsfs_cache", sizeof(struct vvsfs_inode_info), 0, 0, NULL);
    if(!vvsfs_inode_cache)
        return -ENOMEM;
    return 0;
}

/***********************************************************************
 * @name  vvsfs_destroy_inode_cache
 * @brief De-allocate the inode cache
***********************************************************************/
void vvsfs_destroy_inode_cache(void)
{
    if (DEBUG) printk("vvsfs - destroy_inode_cache ");

    kmem_cache_destroy(vvsfs_inode_cache);
}

/***********************************************************************
 * @name  vvsfs_alloc_inode
 * @param sb: the super_block
 * @brief implements the super operation to allocate a new inode
***********************************************************************/
static struct inode * vvsfs_alloc_inode(struct super_block *sb)
{
    struct vvsfs_inode_info *c_inode =
        kmem_cache_alloc(vvsfs_inode_cache, GFP_KERNEL);

    if (DEBUG) printk("vvsfs - alloc_inode ");

    if (!c_inode) return NULL;

    inode_init_once(&c_inode->vfs_inode);
    return &c_inode->vfs_inode;
}

/***********************************************************************
 * @name  vvsfs_destroy_inode
 * @param inode: the inode
 * @brief Deallocate the inode cache.
***********************************************************************/
static void vvsfs_destroy_inode(struct inode *inode)
{
    struct vvsfs_inode_info *c_inode = container_of(inode, struct vvsfs_inode_info, vfs_inode);
    kmem_cache_free(vvsfs_inode_cache, c_inode);
}

/***********************************************************************
 * @name  vvsfs_iget
 * @param sb: the super_block
 * @param ino: the inode
 * @brief get the inode from the super block
***********************************************************************/
struct inode *vvsfs_iget(struct super_block *sb, unsigned long ino)
{
    struct inode *inode;
    struct vvsfs_inode * disk_inode;
    struct vvsfs_inode_info * inode_info;
    struct buffer_head *bh;
    struct vvsfs_sb_info * sbi= sb->s_fs_info;
    uint32_t inode_block;
    uint32_t inode_offset;
    int i;
    char defaultPassword[VVSFS_MAX_PASSWORD_LENGTH];

    if (DEBUG)
    {
        printk("vvsfs - iget - ino : %d", (unsigned int) ino);
        printk(" super %p\n", sb);
    }

    inode = iget_locked(sb, ino);
    if(!inode)
        return ERR_PTR(-ENOMEM);
    if(!(inode->i_state & I_NEW))
        return inode;

    inode_info = VVSFS_I(inode);

    inode_block = vvsfs_get_inode_block(ino);
    inode_offset = vvsfs_get_inode_offset(ino);

    bh = sb_bread(sb, inode_block);
    if(!bh) {
        printk("vvsfs - iget - failed sb_read");
        return ERR_PTR(-EIO);
    }

    disk_inode = (struct vvsfs_inode *)(bh->b_data + inode_offset);

    memset(defaultPassword,0,VVSFS_MAX_PASSWORD_LENGTH);
    if(memcmp(disk_inode->password,defaultPassword,VVSFS_MAX_PASSWORD_LENGTH)!=0
    && memcmp(sbi->password,disk_inode->password,VVSFS_MAX_PASSWORD_LENGTH)!=0)
    {
        printk("vvsfs - iget - password not correct");
        return ERR_PTR(-EPERM);
    }
    inode->i_mode = disk_inode->i_mode;
    inode->i_size = disk_inode->i_size;

    inode->i_atime.tv_sec = (time64_t) disk_inode->i_atime;
    inode->i_atime.tv_nsec = 0;
    inode->i_mtime.tv_sec = (time64_t) disk_inode->i_mtime;
    inode->i_mtime.tv_nsec = 0;
    inode->i_ctime.tv_sec = (time64_t) disk_inode->i_ctime;
    inode->i_ctime.tv_nsec = 0;


    // set the link count; note that we can't set inode->i_nlink directly; we
    // need to use the set_nlink function here.
    set_nlink(inode, disk_inode->i_links_count);
    inode->i_blocks = disk_inode->i_data_blocks_count * (VVSFS_BLOCKSIZE/VVSFS_SECTORSIZE);

    inode_info->i_db_count = disk_inode->i_data_blocks_count;
    /* store data blocks in cache */
    for(i=0; i < VVSFS_N_BLOCKS; ++i)
        inode_info->i_data[i] = disk_inode->i_block[i];

    // Currently we just filled the various time information with the current time,
    // since we don't keep this information on disk. You will need to change this
    // if you save this information on disk.
    inode->i_ctime = inode->i_mtime = inode->i_atime = current_time(inode);

    if (S_ISDIR(inode->i_mode))
    {
        inode->i_op = &vvsfs_dir_inode_operations;
        inode->i_fop = &vvsfs_dir_operations;
    }
    else
    {
        inode->i_op = &vvsfs_file_inode_operations;
        inode->i_fop = &vvsfs_file_operations;
        inode->i_mapping->a_ops = &vvsfs_as_operations;
    }

    brelse(bh);

    unlock_new_inode(inode);

    return inode;
}

/***********************************************************************
 * @name  vvsfs_put_super
 * @param sb: the super_block
 * @brief deallocate memory space taken up by the super block info when unmounted
***********************************************************************/
static void vvsfs_put_super(struct super_block *sb)
{
    struct vvsfs_sb_info *sbi = sb->s_fs_info;

    if (DEBUG)
        printk("vvsfs - put_super\n");

    if(sbi)
    {
        kfree(sbi->imap);
        kfree(sbi->dmap);
        kfree(sbi);
    }

}

/***********************************************************************
 * @name  count_bits
 * @param p: the pointer to a char
 * @brief counts how many bits are 1 in a byte
***********************************************************************/
unsigned char count_bits(unsigned char *p){
    const unsigned char oneBits[] = {0,1,1,2,1,2,2,3,1,2,2,3,2,3,3,4};
    unsigned char x = *p;
    unsigned char results;
    results = oneBits[x&0x0f];
    results += oneBits[x>>4];
    return results;
}

/***********************************************************************
 * @name  vvsfs_statfs
 * @param dentry: the directory entry
 * @param buf: the to be filled kstatfs struct
 * @brief report various stats of superblock
***********************************************************************/
static int vvsfs_statfs(struct dentry *dentry, struct kstatfs *buf)
{
    struct super_block *sb = dentry->d_sb;
    struct vvsfs_sb_info * sbi = sb->s_fs_info;
    uint8_t* ptr_imap = sbi ->imap;
    uint8_t* ptr_dmap = sbi ->dmap;
    int inodes=0;
    int i =0;
    int datablocks =0;

    if (DEBUG)
        printk("vvsfs - statfs\n");

    buf->f_namelen = VVSFS_MAXNAME;
    buf->f_type = VVSFS_MAGIC;
    buf->f_bsize = VVSFS_BLOCKSIZE;
    buf->f_fsid.val[0] = (u32)sbi->id;
    buf->f_fsid.val[1] = (u32)(sbi->id >> 32);
    buf->f_flags = sbi->flags;

    // count free inode
    for(i =0;i< VVSFS_IMAP_SIZE;i++){
        inodes = inodes +(int)count_bits(ptr_imap);
        ptr_imap++;
    }
    buf->f_files = inodes;
    buf->f_ffree = (VVSFS_IMAP_SIZE * 8 - inodes);

    // count free data block
    for(i =0;i< VVSFS_DMAP_SIZE;i++){
        datablocks = datablocks +(int)count_bits(ptr_dmap);
        ptr_dmap++;
    }
    buf->f_blocks = VVSFS_MAXBLOCKS;
    buf->f_bfree = (VVSFS_MAXBLOCKS - 4 - inodes - datablocks);
    buf->f_bavail = buf->f_bfree;

    return 0;
}

/***********************************************************************
 * @name  vvsfs_fill_super
 * @param s: the super block
 * @param data: the user input data
 * @param silent: the silent flag
 * @brief Fill the super_block structure with information specific to vvsfs
***********************************************************************/
static int vvsfs_fill_super(struct super_block *s, void *data, int silent)
{
    struct inode *root_inode;
    int hblock;
    struct buffer_head *bh;
    uint32_t magic;
    struct vvsfs_sb_info * sbi;

    if (DEBUG) printk("vvsfs - fill super\n");

    s->s_flags = ST_NOSUID | SB_NOEXEC;
    s->s_op = &vvsfs_ops;
    s->s_magic = VVSFS_MAGIC;

    hblock = bdev_logical_block_size(s->s_bdev);
    if (hblock > VVSFS_BLOCKSIZE)
    {
        printk("vvsfs - device blocks are too small!!");
        return -1;
    }

    sb_set_blocksize(s, VVSFS_BLOCKSIZE);

    /* Read first block of the superblock.
        For this basic version, it contains just the magic number. */

    bh = sb_bread(s, 0);
    magic = *((uint32_t *) bh->b_data);
    if(magic != VVSFS_MAGIC) {
        printk("vvsfs - wrong magic number\n");
        return -EINVAL;
    }
    brelse(bh);

    /* Allocate super block info to load inode & data map */
    sbi = kzalloc(sizeof(struct vvsfs_sb_info), GFP_KERNEL);
    if(!sbi)
    {
        printk("vvsfs - error allocating vvsfs_sb_info");
        return -ENOMEM;
    }

    /* Load the inode map */
    sbi->imap = kzalloc(VVSFS_IMAP_SIZE, GFP_KERNEL);
    if(!sbi->imap)
        return -ENOMEM;
    bh = sb_bread(s, 1);
    if(!bh)
        return -EIO;
    memcpy(sbi->imap, bh->b_data, VVSFS_IMAP_SIZE);
    brelse(bh);

    /* Load the data map. Note that the data map occupies 2 blocks.  */
    sbi->dmap = kzalloc(VVSFS_DMAP_SIZE, GFP_KERNEL);
    if(!sbi->dmap)
        return -ENOMEM;
    bh = sb_bread(s, 2);
    if(!bh) return -EIO;
    memcpy(sbi->dmap, bh->b_data, VVSFS_BLOCKSIZE);
    brelse(bh);
    bh = sb_bread(s, 3);
    if(!bh) return -EIO;
    memcpy(sbi->dmap + VVSFS_BLOCKSIZE, bh->b_data, VVSFS_BLOCKSIZE);
    brelse(bh);

    sbi->flags= s->s_flags;
    sbi->id = huge_encode_dev(s->s_bdev->bd_dev);

    memset(sbi->password,0,VVSFS_MAX_PASSWORD_LENGTH);
    if(data){
        int len = strlen((char*)data);
        if(len >= VVSFS_MAX_PASSWORD_LENGTH){
            len =VVSFS_MAX_PASSWORD_LENGTH-1;
        }
        printk("vvsfs_fill_super - password setted\n");
        // sbi->password = kzalloc(len+1, GFP_KERNEL);
        memcpy(sbi->password,data,len);
    }

    /* Attach the bitmaps to the in-memory super_block s */
    s->s_fs_info = sbi;

    /* Read the root inode from disk */
    root_inode = vvsfs_iget(s, 1);

    if(IS_ERR(root_inode))
    {
        printk("vvsfs - fill_super - error getting root inode");
        return PTR_ERR(root_inode);
    }

    /* Initialise the owner */
    inode_init_owner(&init_user_ns, root_inode, NULL, root_inode->i_mode);
    mark_inode_dirty(root_inode);

    s->s_root = d_make_root(root_inode);

    if(!s->s_root) {
        printk("vvsfs - fill_super - failed setting up root directory");
        iput(root_inode);
        return -ENOMEM;
    }

    if (DEBUG) printk("vvsfs - fill super done\n");

    return 0;
}

/***********************************************************************
 * @name  vvsfs_sync_fs
 * @param sb: the super block
 * @param wait: the wait time
 * @param silent: the silent flag
 * @brief writes super block data to disk
***********************************************************************/
static int vvsfs_sync_fs(struct super_block *sb, int wait)
{
    struct vvsfs_sb_info *sbi = sb->s_fs_info;
    struct buffer_head *bh;

    if(DEBUG) {
        printk("vvsfs -- sync_fs");
    }

    /* Write the inode map to disk */
    bh = sb_bread(sb, 1);
    if(!bh)
        return -EIO;
    memcpy(bh->b_data, sbi->imap, VVSFS_IMAP_SIZE);
    mark_buffer_dirty(bh);
    if(wait) sync_dirty_buffer(bh);
    brelse(bh);

    /* Write the data map */

    bh = sb_bread(sb, 2);
    if(!bh) return -EIO;
    memcpy(bh->b_data, sbi->dmap, VVSFS_BLOCKSIZE);
    mark_buffer_dirty(bh);
    if(wait) sync_dirty_buffer(bh);
    brelse(bh);

    bh = sb_bread(sb, 3);
    if(!bh) return -EIO;
    memcpy(bh->b_data, sbi->dmap + VVSFS_BLOCKSIZE,  VVSFS_BLOCKSIZE);
    mark_buffer_dirty(bh);
    if(wait) sync_dirty_buffer(bh);
    brelse(bh);

    return 0;
}

static struct super_operations vvsfs_ops =
{
    statfs:         vvsfs_statfs,
    put_super:      vvsfs_put_super,
    alloc_inode:    vvsfs_alloc_inode,
    destroy_inode:  vvsfs_destroy_inode,
    write_inode:    vvsfs_write_inode,
    sync_fs:        vvsfs_sync_fs,
};

// mounting the file system -- leave as is.
static struct dentry *vvsfs_mount(struct file_system_type *fs_type,
                                  int flags,
                                  const char *dev_name,
                                  void *data)
{
    return mount_bdev(fs_type, flags, dev_name, data, vvsfs_fill_super);
}

static struct file_system_type vvsfs_type =
{
    .owner      = THIS_MODULE,
    .name       = "vvsfs",
    .mount      = vvsfs_mount,
    .kill_sb    = kill_block_super,
    .fs_flags   = FS_REQUIRES_DEV,
};

static int __init vvsfs_init(void)
{
    int ret = vvsfs_init_inode_cache();
    if (ret) {
        printk("inode cache creation failed");
        return ret;
    }

    printk("Registering vvsfs\n");
    return register_filesystem(&vvsfs_type);
}

static void __exit vvsfs_exit(void)
{
    printk("Unregistering the vvsfs.\n");
    unregister_filesystem(&vvsfs_type);
    vvsfs_destroy_inode_cache();
}

module_init(vvsfs_init);
module_exit(vvsfs_exit);
MODULE_LICENSE("GPL");
