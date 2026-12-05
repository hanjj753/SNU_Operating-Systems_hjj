// File system implementation.  Five layers:
//   + Blocks: allocator for raw disk blocks.
//   + Log: crash recovery for multi-step updates.
//   + Files: inode allocator, reading, writing, metadata.
//   + Directories: inode with special contents (list of other inodes!)
//   + Names: paths like /usr/rtm/xv6/fs.c for convenient naming.
//
// This file contains the low-level file system manipulation
// routines.  The (higher-level) system call implementations
// are in sysfile.c.

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "spinlock.h"
#include "proc.h"
#include "sleeplock.h"
#include "fs.h"
#include "buf.h"
#include "file.h"

#define min(a, b) ((a) < (b) ? (a) : (b))
// there should be one superblock per disk device, but we run with
// only one device
struct superblock sb;
#ifdef SNU
static struct sleeplock fatlock; // block 할당, 해제시 사용할 lock
/*
fatlock 획득
  → freehead 확인
  → FAT 연결 변경
  → freehead와 freeblks 변경
  → superblock 기록 요청
fatlock 해제
*/
#endif

// Read the super block.
static void
readsb(int dev, struct superblock *sb)
{
  struct buf *bp;

  bp = bread(dev, 1);
  memmove(sb, bp->data, sizeof(*sb));
  brelse(bp);
}

// Init fs
void
fsinit(int dev)
{
  readsb(dev, &sb);
  #ifdef SNU
  if (sb.magic != FSMAGIC_DEFAT)
    panic("invalid file system");
  #else
  if (sb.magic != FSMAGIC)
    panic("invalid file system");
  #endif
  initlog(dev, &sb);
  readsb(dev, &sb);
  ireclaim(dev);
}

// Zero a block.
static void
bzero(int dev, int bno)
{
  struct buf *bp;

  bp = bread(dev, bno);
  memset(bp->data, 0, BSIZE);
  log_write(bp);
  brelse(bp);
}

// Blocks.
#ifdef SNU
// FAT[b]를 읽는다.
static uint
fatget(uint dev, uint b)
{
  struct buf *bp = bread(dev, FBLOCK(b, sb)); // fat block을 읽어온다 (1024byte)
  ushort *entries = (ushort *)bp->data; //16 bit 데이터 한 개씩 포인터로 보겠다
  uint next = entries[b % FATPB]; // 600 // 512 = 88 -> 2번쨰 fat block에서 88번째 entry

  brelse(bp); // release locked buffer
  return next;
}

// FAT[b]를 next로 바꾼다.
// 호출자는 begin_op()/end_op() 안에 있어야 한다.
static void
fatset(uint dev, uint b, uint next)
{
  struct buf *bp = bread(dev, FBLOCK(b, sb));
  ushort *entries = (ushort *)bp->data;

  if (entries[b % FATPB] != next) {
    entries[b % FATPB] = next;
    log_write(bp);
  }

  brelse(bp);
}

// 변경된 superblock을 log에 기록한다.
static void
writesb(uint dev)
{
  struct buf *bp = bread(dev, 1); // superblock 읽는다

  memmove(bp->data, &sb, sizeof(sb));
  log_write(bp);

  brelse(bp);
}
#endif

// Allocate a zeroed disk block.
// returns 0 if out of disk space.
static uint
balloc(uint dev)
{
#ifdef SNU
  uint b;
  
  acquiresleep(&fatlock);

  b = sb.freehead;
  if (b == FAT_EOC) { // 남은 freeblk이 없다
    releasesleep(&fatlock);
    return 0;
  }

  //free list의 첫 block이 가리키는 걸 freehead로 재설정 -> 원래 첫 block 분리
  sb.freehead = fatget(dev, b);

  //분리한 block을 단독 체인
  fatset(dev, b, FAT_EOC);

  sb.freeblks--;
  writesb(dev);

  releasesleep(&fatlock);

  // 이전 파일의 데이터가 남지 않도록 초기화한 후 return한다.
  bzero(dev, b);
  return b;

#else
  int b, bi, m;
  struct buf *bp;

  bp = 0;
  for (b = 0; b < sb.size; b += BPB) {
    bp = bread(dev, BBLOCK(b, sb));
    for (bi = 0; bi < BPB && b + bi < sb.size; bi++) {
      m = 1 << (bi % 8);
      if ((bp->data[bi / 8] & m) == 0) { // Is block free?
        bp->data[bi / 8] |= m;           // Mark block in use.
        log_write(bp);
        brelse(bp);
        bzero(dev, b + bi);
        return b + bi;
      }
    }
    brelse(bp);
  }
  printk("balloc: out of blocks\n");
  return 0;
#endif
}

// Free a disk block.
static void
bfree(int dev, uint b)
{
  #ifdef SNU
  // 데이터 영역의 블록만 해제할 수 있다.
  if (b < sb.size - sb.nblocks || b >= sb.size)
    panic("bfree: invalid block");
  
  acquiresleep(&fatlock);

  fatset(dev, b, sb.freehead); // 반환할 블록이 기존 free list의 머리를 가리키게 한다.
  sb.freehead = b;
  sb.freeblks++;

  writesb(dev);
  releasesleep(&fatlock);

  #else
  struct buf *bp;
  int bi, m;

  bp = bread(dev, BBLOCK(b, sb));
  bi = b % BPB;
  m = 1 << (bi % 8);
  if ((bp->data[bi / 8] & m) == 0)
    panic("freeing free block");
  bp->data[bi / 8] &= ~m;
  log_write(bp);
  brelse(bp);
  #endif
}

// Inodes.
//
// An inode describes a single unnamed file.
// The inode disk structure holds metadata: the file's type,
// its size, the number of links referring to it, and the
// list of blocks holding the file's content.
//
// The inodes are laid out sequentially on disk at block
// sb.inodestart. Each inode has a number, indicating its
// position on the disk.
//
// The kernel keeps a table of in-use inodes in memory
// to provide a place for synchronizing access
// to inodes used by multiple processes. The in-memory
// inodes include book-keeping information that is
// not stored on disk: ip->ref and ip->valid.
//
// An inode and its in-memory representation go through a
// sequence of states before they can be used by the
// rest of the file system code.
//
// * Allocation: an inode is allocated if its type (on disk)
//   is non-zero. ialloc() allocates, and iput() frees if
//   the reference and link counts have fallen to zero.
//
// * Referencing in table: an entry in the inode table
//   is free if ip->ref is zero. Otherwise ip->ref tracks
//   the number of in-memory pointers to the entry (open
//   files and current directories). iget() finds or
//   creates a table entry and increments its ref; iput()
//   decrements ref.
//
// * Valid: the information (type, size, &c) in an inode
//   table entry is only correct when ip->valid is 1.
//   ilock() reads the inode from
//   the disk and sets ip->valid, while iput() clears
//   ip->valid if ip->ref has fallen to zero.
//
// * Locked: file system code may only examine and modify
//   the information in an inode and its content if it
//   has first locked the inode.
//
// Thus a typical sequence is:
//   ip = iget(dev, inum)
//   ilock(ip)
//   ... examine and modify ip->xxx ...
//   iunlock(ip)
//   iput(ip)
//
// ilock() is separate from iget() so that system calls can
// get a long-term reference to an inode (as for an open file)
// and only lock it for short periods (e.g., in read()).
// The separation also helps avoid deadlock and races during
// pathname lookup. iget() increments ip->ref so that the inode
// stays in the table and pointers to it remain valid.
//
// Many internal file system functions expect the caller to
// have locked the inodes involved; this lets callers create
// multi-step atomic operations.
//
// The itable.lock spin-lock protects the allocation of itable
// entries. Since ip->ref indicates whether an entry is free,
// and ip->dev and ip->inum indicate which i-node an entry
// holds, one must hold itable.lock while using any of those fields.
//
// An ip->lock sleep-lock protects all ip-> fields other than ref,
// dev, and inum.  One must hold ip->lock in order to
// read or write that inode's ip->valid, ip->size, ip->type, &c.

struct {
  struct spinlock lock;
  struct inode inode[NINODE];
} itable;

void
iinit()
{
  int i = 0;

  initlock(&itable.lock, "itable");
  #ifdef SNU
  initsleeplock(&fatlock, "fat");
  #endif
  for (i = 0; i < NINODE; i++) {
    initsleeplock(&itable.inode[i].lock, "inode");
  }
}

static struct inode *iget(uint dev, uint inum);

// Allocate an inode on device dev.
// Mark it as allocated by  giving it type type.
// Returns an unlocked but allocated and referenced inode,
// or NULL if there is no free inode.
struct inode *
ialloc(uint dev, short type)
{
  int inum;
  struct buf *bp;
  struct dinode *dip;

  for (inum = 1; inum < sb.ninodes; inum++) {
    bp = bread(dev, IBLOCK(inum, sb));
    dip = (struct dinode *)bp->data + inum % IPB;
    if (dip->type == 0) { // a free inode
      memset(dip, 0, sizeof(*dip));
      dip->type = type;
      log_write(bp); // mark it allocated on the disk
      brelse(bp);
      return iget(dev, inum);
    }
    brelse(bp);
  }
  printk("ialloc: no inodes\n");
  return 0;
}

// Copy a modified in-memory inode to disk.
// Must be called after every change to an ip->xxx field
// that lives on disk.
// Caller must hold ip->lock.
void
iupdate(struct inode *ip)
{
  struct buf *bp;
  struct dinode *dip;

  bp = bread(ip->dev, IBLOCK(ip->inum, sb));
  dip = (struct dinode *)bp->data + ip->inum % IPB;
  dip->type = ip->type;
  dip->major = ip->major;
  dip->minor = ip->minor;
  dip->nlink = ip->nlink;
  dip->size = ip->size;
#ifdef SNU
  dip->startblk = ip->startblk;
#else
  memmove(dip->addrs, ip->addrs, sizeof(ip->addrs));
#endif
  log_write(bp);
  brelse(bp);
}

// Find the inode with number inum on device dev
// and return the in-memory copy. Does not lock
// the inode and does not read it from disk.
static struct inode *
iget(uint dev, uint inum)
{
  struct inode *ip, *empty;

  acquire(&itable.lock);

  // Is the inode already in the table?
  empty = 0;
  for (ip = &itable.inode[0]; ip < &itable.inode[NINODE]; ip++) {
    if (ip->ref > 0 && ip->dev == dev && ip->inum == inum) {
      ip->ref++;
      release(&itable.lock);
      return ip;
    }
    if (empty == 0 && ip->ref == 0) // Remember empty slot.
      empty = ip;
  }

  // Recycle an inode entry.
  if (empty == 0)
    panic("iget: no inodes");

  ip = empty;
  ip->dev = dev;
  ip->inum = inum;
  ip->ref = 1;
  ip->valid = 0;
  release(&itable.lock);

  return ip;
}

// Increment reference count for ip.
// Returns ip to enable ip = idup(ip1) idiom.
struct inode *
idup(struct inode *ip)
{
  acquire(&itable.lock);
  ip->ref++;
  release(&itable.lock);
  return ip;
}

// Lock the given inode.
// Reads the inode from disk if necessary.
void
ilock(struct inode *ip)
{
  struct buf *bp;
  struct dinode *dip;

  if (ip == 0 || ip->ref < 1)
    panic("ilock");

  acquiresleep(&ip->lock);

  if (ip->valid == 0) {
    bp = bread(ip->dev, IBLOCK(ip->inum, sb));
    dip = (struct dinode *)bp->data + ip->inum % IPB;
    ip->type = dip->type;
    ip->major = dip->major;
    ip->minor = dip->minor;
    ip->nlink = dip->nlink;
    ip->size = dip->size;
  #ifdef SNU
    ip->startblk = dip->startblk;
  #else
    memmove(ip->addrs, dip->addrs, sizeof(ip->addrs));
  #endif
    brelse(bp);
    ip->valid = 1;
    if (ip->type == 0)
      panic("ilock: no type");
  }
}

// Unlock the given inode.
void
iunlock(struct inode *ip)
{
  if (ip == 0 || !holdingsleep(&ip->lock) || ip->ref < 1)
    panic("iunlock");

  releasesleep(&ip->lock);
}

// Mark the on-disk inode free.
static void
ifree(uint dev, uint inum)
{
  struct buf *bp = bread(dev, IBLOCK(inum, sb));
  struct dinode *dip = (struct dinode *)bp->data + inum % IPB;
  dip->type = 0;
  log_write(bp);
  brelse(bp);
}

// Drop a reference to an in-memory inode.
// If that was the last reference, the inode table entry can
// be recycled.
// If that was the last reference and the inode has no links
// to it, free the inode (and its content) on disk.
// All calls to iput() must be inside a transaction in
// case it has to free the inode.
void
iput(struct inode *ip)
{
  acquire(&itable.lock);

  // Last reference of an unlinked inode?  Capture dev/inum before ref--,
  // since once ref hits 0, ip may be recycled by a concurrent iget()
  // for a different inum.
  int last = (ip->ref == 1 && ip->valid && ip->nlink == 0);
  uint dev = ip->dev, inum = ip->inum;

  if (last) {
    // ip->ref == 1 means no other process can have ip locked.
    acquiresleep(&ip->lock);
    release(&itable.lock);

    itrunc(ip); // free the data blocks (type stays nonzero on disk)
    ip->valid = 0;

    releasesleep(&ip->lock);

    acquire(&itable.lock);
  }

  ip->ref--;
  release(&itable.lock);

  if (last)
    ifree(dev, inum); // now clear type on disk: inum becomes allocatable
}

// Common idiom: unlock, then put.
void
iunlockput(struct inode *ip)
{
  iunlock(ip);
  iput(ip);
}

void
ireclaim(int dev)
{
  for (int inum = 1; inum < sb.ninodes; inum++) {
    struct inode *ip = 0;
    struct buf *bp = bread(dev, IBLOCK(inum, sb));
    struct dinode *dip = (struct dinode *)bp->data + inum % IPB;
    if (dip->type != 0 && dip->nlink == 0) { // is an orphaned inode
      printk("ireclaim: orphaned inode %d\n", inum);
      ip = iget(dev, inum);
    }
    brelse(bp);
    if (ip) {
      begin_op();
      ilock(ip);
      iunlock(ip);
      iput(ip);
      end_op();
    }
  }
}

// Inode content
//
// The content (data) associated with each inode is stored
// in blocks on the disk. The first NDIRECT block numbers
// are listed in ip->addrs[].  The next NINDIRECT blocks are
// listed in block ip->addrs[NDIRECT].

// Return the disk block address of the nth block in inode ip.
// If there is no such block, bmap allocates one.
// returns 0 if out of disk space.
static uint
bmap(struct inode *ip, uint bn)
{ //파일의 bn번째 블록 번호를 반환하고, 필요한 블록이 없으면 할당하는 함수
  #ifdef SNU
  if (bn >= sb.nblocks) return 0;

  uint addr = ip->startblk;

  if (addr == FAT_EOC) { //빈 파일
    addr = balloc(ip->dev); // 새 블록 할당
    if (addr == 0) return 0;

    ip->startblk = addr;
  }

  // 첫 블록에서 bn번 이동한다.
  for (uint i = 0; i < bn; i++) {
    uint next = fatget(ip->dev, addr); //FAT[b]를 읽는다.

    if(next == FAT_EOC) { // 체인이 끝났으면 새 블록을 연결한다.
      next = balloc(ip->dev);
      if (next == 0) return 0; //alloc 실패
      fatset(ip->dev, addr, next);
    }
    addr = next;
  }

  return addr;

  #else
  uint addr, *a;
  struct buf *bp;

  if (bn < NDIRECT) {
    if ((addr = ip->addrs[bn]) == 0) {
      addr = balloc(ip->dev);
      if (addr == 0)
        return 0;
      ip->addrs[bn] = addr;
    }
    return addr;
  }
  bn -= NDIRECT;

  if (bn < NINDIRECT) {
    // Load indirect block, allocating if necessary.
    if ((addr = ip->addrs[NDIRECT]) == 0) {
      addr = balloc(ip->dev);
      if (addr == 0)
        return 0;
      ip->addrs[NDIRECT] = addr;
    }
    bp = bread(ip->dev, addr);
    a = (uint *)bp->data;
    if ((addr = a[bn]) == 0) {
      addr = balloc(ip->dev);
      if (addr) {
        a[bn] = addr;
        log_write(bp);
      }
    }
    brelse(bp);
    return addr;
  }

  panic("bmap: out of range");
  #endif
}

// Truncate inode (discard contents).
// Caller must hold ip->lock.
void
itrunc(struct inode *ip)
{ //discard contents
  #ifdef SNU
  uint b = ip->startblk;

  while (b != FAT_EOC) {
    uint next = fatget(ip->dev, b);

    bfree(ip->dev, b);
    b = next;
  }

  ip->startblk = 0;
  #else
  int i, j;
  struct buf *bp;
  uint *a;

  for (i = 0; i < NDIRECT; i++) {
    if (ip->addrs[i]) {
      bfree(ip->dev, ip->addrs[i]);
      ip->addrs[i] = 0;
    }
  }

  if (ip->addrs[NDIRECT]) {
    bp = bread(ip->dev, ip->addrs[NDIRECT]);
    a = (uint *)bp->data;
    for (j = 0; j < NINDIRECT; j++) {
      if (a[j])
        bfree(ip->dev, a[j]);
    }
    brelse(bp);
    bfree(ip->dev, ip->addrs[NDIRECT]);
    ip->addrs[NDIRECT] = 0;
  }
  #endif
  ip->size = 0;
  iupdate(ip);
}

// Copy stat information from inode.
// Caller must hold ip->lock.
void
stati(struct inode *ip, struct stat *st)
{
  st->dev = ip->dev;
  st->ino = ip->inum;
  st->type = ip->type;
  st->nlink = ip->nlink;
  st->size = ip->size;
}

// Read data from inode.
// Caller must hold ip->lock.
// If user_dst==1, then dst is a user virtual address;
// otherwise, dst is a kernel address.
int
readi(struct inode *ip, int user_dst, uint64 dst, uint off, uint n)
{
  uint tot, m;
  struct buf *bp;

  if (off > ip->size || off + n < off)
    return 0;
  if (off + n > ip->size)
    n = ip->size - off;

  for (tot = 0; tot < n; tot += m, off += m, dst += m) {
    uint addr = bmap(ip, off / BSIZE);
    if (addr == 0)
      break;
    bp = bread(ip->dev, addr);
    m = min(n - tot, BSIZE - off % BSIZE);
    if (either_copyout(user_dst, dst, bp->data + (off % BSIZE), m) == -1) {
      brelse(bp);
      tot = -1;
      break;
    }
    brelse(bp);
  }
  return tot;
}

// Write data to inode.
// Caller must hold ip->lock.
// If user_src==1, then src is a user virtual address;
// otherwise, src is a kernel address.
// Returns the number of bytes successfully written.
// If the return value is less than the requested n,
// there was an error of some kind.
int
writei(struct inode *ip, int user_src, uint64 src, uint off, uint n)
{ // src 메모리 주소에서 n 바이트씩 가져와 파일의 off 위치부터 쓴다
#ifdef SNU

  uint tot, m;
  struct buf *bp;
  char data[BSIZE];

  if (off > ip->size || off + n < off) 
    return -1;

  // 파일 크기의 상한은 전체 데이터 영역이다.
  if (off + n > sb.nblocks * BSIZE)
    return -1;

  for (tot = 0; tot < n; tot += m, off +=m, src +=m) {
    // 아직 써야 할 바이트 수 vs 현재 파일 블록의 끝까지 남은 바이트 수
    m = min(n-tot, BSIZE - off % BSIZE);

    // 현재 파일에 할당된 블록 수와 비교한다.
    uint blocks = (ip->size + BSIZE - 1) / BSIZE;
    int newblock = off / BSIZE >= blocks;

    // 새 블록은 data로 복사가 성공한 뒤에 할당한다.
    if (newblock && either_copyin(data, user_src, src, m) == -1)
      break;

    uint addr = bmap(ip, off / BSIZE);
    if (addr == 0) break;

    bp = bread(ip->dev, addr);

    if (newblock) {
      memmove(bp->data + off % BSIZE, data, m);
    } else if(either_copyin(bp->data + off % BSIZE, user_src, src, m) == -1) {
      // 중간에 실패하면 앞에서 바꾼 일부 바이트를 log에 저장.
      log_write(bp);
      brelse(bp);
      break;
    }

    log_write(bp);
    brelse(bp);
  }

  if (off > ip->size)
    ip->size = off;

  iupdate(ip);
  return tot;

#else
  uint tot, m;
  struct buf *bp;

  if (off > ip->size || off + n < off)
    return -1;
  if (off + n > MAXFILE * BSIZE)
    return -1;

  for (tot = 0; tot < n; tot += m, off += m, src += m) {
    uint addr = bmap(ip, off / BSIZE);
    if (addr == 0)
      break;
    bp = bread(ip->dev, addr);
    m = min(n - tot, BSIZE - off % BSIZE);
    if (either_copyin(bp->data + (off % BSIZE), user_src, src, m) == -1) {
      // Might have partially updated the block, so we need to log it.
      log_write(bp);
      brelse(bp);
      break;
    }
    log_write(bp);
    brelse(bp);
  }

  if (off > ip->size)
    ip->size = off;

  // write the i-node back to disk even if the size didn't change
  // because the loop above might have called bmap() and added a new
  // block to ip->addrs[].
  iupdate(ip);

  return tot;
#endif
}

// Directories

int
namecmp(const char *s, const char *t)
{
  return strncmp(s, t, DIRSIZ);
}

// Look for a directory entry in a directory.
// If found, set *poff to byte offset of entry.
struct inode *
dirlookup(struct inode *dp, char *name, uint *poff)
{
  uint off, inum;
  struct dirent de;

  if (dp->type != T_DIR)
    panic("dirlookup not DIR");

  for (off = 0; off < dp->size; off += sizeof(de)) {
    if (readi(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
      panic("dirlookup read");
    if (de.inum == 0)
      continue;
    if (namecmp(name, de.name) == 0) {
      // entry matches path element
      if (poff)
        *poff = off;
      inum = de.inum;
      return iget(dp->dev, inum);
    }
  }

  return 0;
}

// Write a new directory entry (name, inum) into the directory dp.
// Returns 0 on success, -1 on failure (e.g. out of disk blocks).
int
dirlink(struct inode *dp, char *name, uint inum)
{
  int off;
  struct dirent de;
  struct inode *ip;

  // Check that name is not present.
  if ((ip = dirlookup(dp, name, 0)) != 0) {
    iput(ip);
    return -1;
  }

  // Look for an empty dirent.
  for (off = 0; off < dp->size; off += sizeof(de)) {
    if (readi(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
      panic("dirlink read");
    if (de.inum == 0)
      break;
  }

  strncpy(de.name, name, DIRSIZ);
  de.inum = inum;
  if (writei(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
    return -1;

  return 0;
}

// Paths

// Copy the next path element from path into name.
// Return a pointer to the element following the copied one.
// The returned path has no leading slashes,
// so the caller can check *path=='\0' to see if the name is the last one.
// If no name to remove, return 0.
//
// Examples:
//   skipelem("a/bb/c", name) = "bb/c", setting name = "a"
//   skipelem("///a//bb", name) = "bb", setting name = "a"
//   skipelem("a", name) = "", setting name = "a"
//   skipelem("", name) = skipelem("////", name) = 0
//
static char *
skipelem(char *path, char *name)
{
  char *s;
  int len;

  while (*path == '/')
    path++;
  if (*path == 0)
    return 0;
  s = path;
  while (*path != '/' && *path != 0)
    path++;
  len = path - s;
  if (len >= DIRSIZ)
    memmove(name, s, DIRSIZ);
  else {
    memmove(name, s, len);
    name[len] = 0;
  }
  while (*path == '/')
    path++;
  return path;
}

// Look up and return the inode for a path name.
// If parent != 0, return the inode for the parent and copy the final
// path element into name, which must have room for DIRSIZ bytes.
// Must be called inside a transaction since it calls iput().
static struct inode *
namex(char *path, int nameiparent, char *name)
{
  struct inode *ip, *next;

  if (*path == '/')
    ip = iget(ROOTDEV, ROOTINO);
  else
    ip = idup(myproc()->cwd);

  while ((path = skipelem(path, name)) != 0) {
    ilock(ip);
    if (ip->type != T_DIR) {
      iunlockput(ip);
      return 0;
    }
    if (ip->nlink == 0) {
      iunlockput(ip);
      return 0;
    }
    if (nameiparent && *path == '\0') {
      // Stop one level early.
      iunlock(ip);
      return ip;
    }
    if ((next = dirlookup(ip, name, 0)) == 0) {
      iunlockput(ip);
      return 0;
    }
    iunlockput(ip);
    ip = next;
  }
  if (nameiparent) {
    iput(ip);
    return 0;
  }
  return ip;
}

struct inode *
namei(char *path)
{
  char name[DIRSIZ];
  return namex(path, 0, name);
}

struct inode *
nameiparent(char *path, char *name)
{
  return namex(path, 1, name);
}


#ifdef SNU
// Number of free data blocks; reported by ^f on the console.
uint
fsfreeblks(void)
{ // TODO: return the number of free data blocks.
  return sb.freeblks;
}


// Reorganize the data region so that every file occupies a consecutive run
// of blocks and all blocks in use are packed at its start.
// Returns the number of blocks relocated, or -1 if the file system cannot be
// defragmented. See Part 4 of the project specification for the full list of
// conditions the result must satisfy.

static struct {
  ushort next[NFATMAX * FATPB]; // 현재 FAT[b]의 복사본 
  ushort prev[FSSIZE_MAX];      // 같은 체인에서 b의 이전 블록. 체인 머리면 0
  uint owner[FSSIZE_MAX];       // chain의 소유 inode 번호. free면 0, 아직 조사하지 않았으면 ~0U

  ushort target[FSSIZE_MAX]; // 목표 슬롯 → 원래 블록 번호
  ushort where[FSSIZE_MAX];  // 원래 블록 번호 → 현재 위치
  ushort at[FSSIZE_MAX];     // 현재 위치 → 원래 블록 번호

  char data[BSIZE];

  uchar dirty[FSSIZE_MAX]; // 현재 트랜잭션에 예약한 home block
  uint ndirty;            // 서로 다른 블록 수
} df;

static int
defragscan(uint dev)
{ // 모든 파일 체인과 free list를 조사해 owner[], prev[]를 채우는 함수
  uint first = sb.size - sb.nblocks;
  uint used = 0;

  // 1. 디스크의 모든 할당된 inode를 조사한다.
  for (uint inum = 1; inum < sb.ninodes; inum++) {
    struct buf *bp = bread(dev, IBLOCK(inum, sb));
    struct dinode din = *((struct dinode *)bp->data + inum % IPB);
    brelse(bp);

    if (din.type == 0) //inode가 사용되고 있지 않은 상태
      continue;

    if (din.size > sb.nblocks * BSIZE)
      return -1;

    uint prev = 0;
    uint count = 0;

    for (uint b = din.startblk; b != FAT_EOC; b = df.next[b]) { //inode가 가리키는 startblock 부터 block 순회
      if (b < first || b >= sb.size || df.owner[b] != ~0U) return -1; // of.owner 이 처음에 0xff=~0U이므로 두 번 접근하면 안되니 오류 발생

      df.owner[b] = inum;
      df.prev[b] = prev;

      prev = b;
      count++;
      used++; // 현재 사용중인 data block 수
    }

    if (count != (din.size + BSIZE - 1) / BSIZE) // block 개수 맞는지 검사
      return -1;
  }

  // 2. free list를 조사한다.
  uint prev = 0;
  uint freecount = 0;

  for (uint b = sb.freehead; b != FAT_EOC; b = df.next[b]) {
    if (b < first || b >= sb.size || df.owner[b] != ~0U)
      return -1;

    df.owner[b] = 0;
    df.prev[b] = prev;

    prev = b;
    freecount++;
  }

  if (freecount != sb.freeblks || used + freecount != sb.nblocks) // freeblock 개수 맞는지 + 전체 block 개수 맞는지 검사
    return -1;

  return used;
}

static int
defragplan(uint dev, uint used)
{
  uint first = sb.size - sb.nblocks; // data block 시작 위치
  uint n = 0;

  // 아직 이동하지 않았으므로 원래 번호와 현재 위치가 같다.
  for (uint b = first; b < sb.size; b++) {
    df.where[b] = b;
    df.at[b] = b;
  }

  for (uint inum = 1; inum < sb.ninodes; inum++) {
    struct buf *bp = bread(dev, IBLOCK(inum, sb));
    struct dinode din = *((struct dinode *)bp->data + inum % IPB);
    brelse(bp);

    if (din.type == 0) // 안 쓰는 inode
      continue;

    for (uint b = din.startblk; b != FAT_EOC; b = df.next[b]) {
      if (n >= used) return -1;

      df.target[n++] = b;
    }
  }

  return n == used ? 0 : -1;
}

static uint 
swapped(uint n, uint a, uint b)
{
  return n == a ? b : n == b ? a : n;
}

// 메모리 복사본과 실제 FAT를 함께 갱신한다.
static void
defragset(uint dev, uint b, uint next)
{
  df.next[b] = next;
  fatset(dev, b, next);
}

// 파일 또는 free list의 시작 위치를 갱신한다.
static void
defraghead(uint dev, uint owner, uint head)
{
  if (owner == 0) { //freehead 바로 갱신
    sb.freehead = head;
    writesb(dev);
  } else {
    struct buf *bp = bread(dev, IBLOCK(owner, sb));
    struct dinode *dip = (struct dinode *)bp->data + owner % IPB;

    dip->startblk = head;
    log_write(bp);
    brelse(bp);
  }
}

static void
defragreserve(uint *blocks, uint n)
{
  uint extra = 0;

  // 중복과 이미 예약된 블록을 제외한 추가 블록 수.
  for (uint i = 0; i < n; i++) {
    if (blocks[i] >= sb.size)
      panic("defrag: invalid reservation");

    uint j;
    for (j = 0; j < i; j++) {
      if (blocks[j] == blocks[i])
        break;
    }

    if (j == i && !df.dirty[blocks[i]])
      extra++;
  }

  // 교환을 시작하기 전에 기존 트랜잭션을 마친다.
  if (df.ndirty + extra > MAXOPBLOCKS) {
    end_op();
    begin_op();

    memset(df.dirty, 0, sizeof(df.dirty));
    df.ndirty = 0;
  }

  for (uint i = 0; i < n; i++) {
    if (!df.dirty[blocks[i]]) {
      df.dirty[blocks[i]] = 1;
      df.ndirty++;
    }
  }

  if (df.ndirty > MAXOPBLOCKS)
    panic("defrag: write budget");
}

static void
defragswap(uint dev, uint a, uint b)
{ //a 와 b swap
  if (a == b)
    return;

  // 변경 전 연결 정보를 모두 보관한다.
  uint pa = df.prev[a], pb = df.prev[b];
  uint na = df.next[a], nb = df.next[b];
  uint oa = df.owner[a], ob = df.owner[b];

  uint blocks[6], n = 0;

  // 실제로 기록할 데이터 블록.
  blocks[n++] = b;
  if (ob != 0)
    blocks[n++] = a;

  // 값이 달라지는 FAT 엔트리의 블록.
  if (na != swapped(nb, a, b))
    blocks[n++] = FBLOCK(a, sb);
  if (nb != swapped(na, a, b))
    blocks[n++] = FBLOCK(b, sb);

  // a를 가리키던 선행 연결 또는 체인 머리.
  if (pa == 0)
    blocks[n++] = oa ? IBLOCK(oa, sb) : 1;
  else if (pa != a && pa != b)
    blocks[n++] = FBLOCK(pa, sb);

  // b를 가리키던 선행 연결 또는 체인 머리.
  if (pb == 0)
    blocks[n++] = ob ? IBLOCK(ob, sb) : 1;
  else if (pb != a && pb != b)
    blocks[n++] = FBLOCK(pb, sb);

  defragreserve(blocks, n);

  // 1. 데이터 이동
  struct buf *src = bread(dev, a);
  struct buf *dst = bread(dev, b);

  memmove(df.data, src->data, BSIZE);

  if (ob != 0) {
    // b도 사용 중이면 그 데이터를 a로 옮긴다.
    memmove(src->data, dst->data, BSIZE);
    log_write(src);
  }

  memmove(dst->data, df.data, BSIZE);
  log_write(dst);

  brelse(src);
  brelse(dst);

  // 2. 교환한 두 블록의 다음 연결을 갱신한다.
  defragset(dev, a, swapped(nb, a, b));
  defragset(dev, b, swapped(na, a, b));

  // 3. 두 블록을 가리키던 선행 연결 또는 체인 머리를 갱신한다.
  if (pa == 0)
    defraghead(dev, oa, b);
  else if (pa != a && pa != b)
    defragset(dev, pa, b);

  if (pb == 0)
    defraghead(dev, ob, a);
  else if (pb != a && pb != b)
    defragset(dev, pb, a);

  // 4. 메모리의 역방향 연결과 소유자를 갱신한다.
  df.prev[a] = swapped(pb, a, b);
  df.prev[b] = swapped(pa, a, b);

  if (na != 0 && na != a && na != b)
    df.prev[na] = b;
  if (nb != 0 && nb != a && nb != b)
    df.prev[nb] = a;

  df.owner[a] = ob;
  df.owner[b] = oa;

  // 5. 원래 블록 번호와 현재 위치의 대응을 갱신한다.
  uint ida = df.at[a], idb = df.at[b];

  df.at[a] = idb;
  df.at[b] = ida;
  df.where[ida] = b;
  df.where[idb] = a;

}

static void
defragfreelist(uint dev, uint used)
{
  uint start = sb.size - sb.nblocks + used;
  uint head = start < sb.size ? start : FAT_EOC;
  uint blocks[NFATMAX + 1];
  uint n = 0;
  uint last = ~0U;

  // 변경할 FAT 블록들을 먼저 수집한다.
  for (uint b = start; b < sb.size; b++) {
    uint next = b + 1 < sb.size ? b + 1 : FAT_EOC;

    if (df.next[b] != next) {
      uint fb = FBLOCK(b, sb);

      // b가 증가하므로 같은 FAT 블록은 한 번만 추가된다.
      if (fb != last) {
        blocks[n++] = fb;
        last = fb;
      }
    }
  }

  if (sb.freehead != head)
    blocks[n++] = 1;

  defragreserve(blocks, n);

  for (uint b = start; b < sb.size; b++) {
    uint next = b + 1 < sb.size ? b + 1 : FAT_EOC;

    defragset(dev, b, next);
    df.prev[b] = b == start ? 0 : b - 1;
  }

  if (sb.freehead != head) {
    sb.freehead = head;
    writesb(dev);
  }
}

static void
defragrefresh(uint dev)
{ // 메모리 inode 갱신 함수
  for (struct inode *ip = itable.inode; ip < itable.inode + NINODE; ip++) {
    acquire(&itable.lock);
    int active = ip->ref > 0 && ip->dev == dev;
    uint inum = ip->inum;
    release(&itable.lock);

    if (!active)
      continue;

    acquiresleep(&ip->lock);

    if (ip->valid) {
      struct buf *bp = bread(dev, IBLOCK(inum, sb));
      struct dinode *dip = (struct dinode *)bp->data + inum % IPB;

      ip->startblk = dip->startblk; // 메모리의 startblk 업데이트
      brelse(bp);
    }

    releasesleep(&ip->lock);
  } 
}

int
defrag(void)
{ // TODO: return the number of blocks relocated.

  if (sb.size > FSSIZE_MAX || sb.nfat > NFATMAX) return -1;

  memset(df.prev, 0, sizeof(df.prev));
  memset(df.owner, 0xff, sizeof(df.owner)); 

  for (uint i = 0; i < sb.nfat; i++) {
    struct buf *bp = bread(ROOTDEV, sb.fatstart + i); //FAT block 읽어와서 df.next에 저장한다.

    memmove(&df.next[i * FATPB], bp->data, BSIZE);

    brelse(bp);
  }

  int used = defragscan(ROOTDEV); // 현재 사용중인 data block 수
  if (used < 0)
    return -1;

  if (defragplan(ROOTDEV, used) < 0)
    return -1;

  uint first = sb.size - sb.nblocks;
  int moved = 0;

  memset(df.dirty, 0, sizeof(df.dirty));
  df.ndirty = 0;
  begin_op();

  for (uint i = 0; i < (uint)used; i++) {
    uint original = df.target[i];
    uint dst = first + i;
    uint src = df.where[original];

    if (original != dst)
      moved++;

    if (src != dst)
      defragswap(ROOTDEV, src, dst);
  }

  defragfreelist(ROOTDEV, used);

  // 마지막 묶음을 커밋한 뒤 메모리 inode를 갱신한다.
  end_op();
  defragrefresh(ROOTDEV);

  return moved;
}
#endif
