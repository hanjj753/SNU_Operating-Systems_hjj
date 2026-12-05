// On-disk file system format.
// Both the kernel and user programs use this header file.

#define ROOTINO 1    // root i-number
#define BSIZE   1024 // block size

// Disk layout:
// [ boot block | super block | log | inode blocks |
//                                          free bit map | data blocks]
//
// mkfs computes the super block and builds an initial file system. The
// super block describes the disk layout:
struct superblock {
  uint magic;      // Must be FSMAGIC
  uint size;       // Size of file system image (blocks)
  uint nblocks;    // Number of data blocks
  uint ninodes;    // Number of inodes.
  uint nlog;       // Number of log blocks
  uint logstart;   // Block number of first log block
  uint inodestart; // Block number of first inode block
#ifdef SNU
  uint nfat;         // Number of FAT blocks
  uint fatstart;     // Block number of first FAT block
  uint freehead;     // Head of the free block list
  uint freeblks;     // Number of free data blocks
#else
  uint bmapstart;    // Block number of first free map block — Not needed for PA5
#endif
};

#ifdef SNU
#define FSMAGIC_DEFAT 0x44464154  // 'D' 'F' 'A' 'T'
#endif
#define FSMAGIC 0x10203040

#ifdef SNU
// A deFAT entry is an unsigned 16-bit value. Anything other than the two
// sentinels below is the number of the next block in the chain of a file,
// or of the free list.
#define FAT_EOC   0       // end of the chain
#define FAT_RSVD  0xFFFF  // a reserved block: boot, super, log, FAT or inode
#endif

#define NDIRECT   12
#define NINDIRECT (BSIZE / sizeof(uint))
#define MAXFILE   (NDIRECT + NINDIRECT)
#define NLINK_MAX 32767 // nlink is a short; refuse links past its maximum

// On-disk inode structure
struct dinode {
  short type;              // File type
  short major;             // Major device number (T_DEVICE only)
  short minor;             // Minor device number (T_DEVICE only)
  short nlink;             // Number of links to inode in file system
  uint size;               // Size of file (bytes)
#ifdef SNU
  uint startblk;        // First block number
#else
  uint addrs[NDIRECT+1];   // Data block addresses — Not needed for PA5
#endif
};

#ifdef SNU
#define FBLOCK(b, sb) ((b) / FATPB + (sb).fatstart) // b 번째 fat이 속한 block 번호
#endif

// Inodes per block.
#define IPB (BSIZE / sizeof(struct dinode))

// Block containing inode i
#define IBLOCK(i, sb) ((i) / IPB + sb.inodestart)

// Bitmap bits per block
#define BPB (BSIZE * 8)

// Block of free map containing bit for block b
#define BBLOCK(b, sb) ((b) / BPB + sb.bmapstart)

// Directory is a file containing a sequence of dirent structures.
#define DIRSIZ 14

// The name field may have DIRSIZ characters and not end in a NUL
// character.
struct dirent {
  ushort inum;
  char name[DIRSIZ] __attribute__((nonstring));
};
