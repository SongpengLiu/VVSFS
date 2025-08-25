#include <sys/vfs.h>
#include <stdlib.h>
#include <stdio.h>

/***********************************************************************
 * @name  main
 * @param argc: the input parameter number
 * @param argv: the input parameters
 * @brief show the super block stats inforamtion
***********************************************************************/
int main(int argc,char **argv)
{
        struct statfs buf;
        if(statfs("./testdir/",&buf)==-1)
        {
                printf("statfs bad\n");
                exit(1);
        }
        printf("type = %d \n",buf.f_type);
        printf("bsize = %d \n",buf.f_bsize);
        printf("blocks = %ld\n",buf.f_blocks);
        printf("bfree = %ld\n",buf.f_bfree);
        printf("bavail = %ld\n",buf.f_bavail);
        printf("files = %ld\n",buf.f_files);
        printf("ffree = %ld\n",buf.f_ffree);
        printf("fsid = %d%d\n",buf.f_fsid.__val[0],buf.f_fsid.__val[1]);
        printf("namelen = %d\n",buf.f_namelen);
        printf("frsize = %d\n",buf.f_frsize);
        printf("flags = %d\n",buf.f_flags);

        return 0;
}