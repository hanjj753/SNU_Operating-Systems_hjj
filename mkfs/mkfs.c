#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <assert.h>

#define stat xv6_stat // avoid clash with host struct stat
#include "kernel/types.h"
#include "kernel/fs.h"
#include "kernel/stat.h"
#include "kernel/param.h"

#ifndef static_assert
#define static_assert(a, b)                                                    \
  do {                                                                         \
    switch (0)                                                                 \
    case 0:                                                                    \
    case (a):;                                                                 \
  } while (0)
#endif

#define NINODES 200

// Disk layout:
// [ boot block | sb block | log | inode blocks | free bit map | data blocks ]

#ifdef SNU
int nfat = (FSSIZE + FATPB - 1) / FATPB;
ushort fat[NFATMAX * FATPB];
#else
int nbitmap = FSSIZE / BPB + 1;
#endif
int ninodeblocks = NINODES / IPB + 1;
int nlog = LOGBLOCKS + 1; // Header followed by LOGBLOCKS data blocks.
int nmeta;   // Number of meta blocks (boot, sb, nlog, inode, bitmap)
int nblocks; // Number of data blocks

int fsfd;
struct superblock sb;
char zeroes[BSIZE];
uint freeinode = 1;
uint freeblock;

void balloc(int);
void wsect(uint, void *);
void winode(uint, struct dinode *);
void rinode(uint inum, struct dinode *ip);
void rsect(uint sec, void *buf);
uint ialloc(ushort type);
void iappend(uint inum, void *p, int n);
void die(const char *);

// convert to riscv byte order
ushort
xshort(ushort x)
{
  ushort y;
  uchar *a = (uchar *)&y;
  a[0] = x;
  a[1] = x >> 8;
  return y;
}

uint
xint(uint x)
{
  uint y;
  uchar *a = (uchar *)&y;
  a[0] = x;
  a[1] = x >> 8;
  a[2] = x >> 16;
  a[3] = x >> 24;
  return y;
}

int
main(int argc, char *argv[])
{
  int i, cc, fd;
  uint rootino, inum, off;
  struct dirent de;
  char buf[BSIZE];
  struct dinode din;

  static_assert(sizeof(int) == 4, "Integers must be 4 bytes!");

  if (argc < 2) {
    fprintf(stderr, "Usage: mkfs fs.img files...\n");
    exit(1);
  }

  assert((BSIZE % sizeof(struct dinode)) == 0);
  assert((BSIZE % sizeof(struct dirent)) == 0);

  fsfd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0666);
  if (fsfd < 0)
    die(argv[1]);

  // 1 fs block = 1 disk sector
  #ifdef SNU
  nmeta = 2 + nlog + nfat + ninodeblocks;
  nblocks = FSSIZE - nmeta;
  #else
  nmeta = 2 + nlog + ninodeblocks + nbitmap;
  nblocks = FSSIZE - nmeta;
  #endif

  #ifdef SNU
  sb.magic = xint(FSMAGIC_DEFAT);
  sb.inodestart = xint(2 + nlog + nfat);
  sb.nfat = xint(nfat);
  sb.fatstart = xint(2 + nlog);
  #else
  sb.magic = FSMAGIC;
  sb.inodestart = xint(2 + nlog);
  sb.bmapstart = xint(2 + nlog + ninodeblocks);
  #endif
  sb.size = xint(FSSIZE);
  sb.nblocks = xint(nblocks);
  sb.ninodes = xint(NINODES);
  sb.nlog = xint(nlog);
  sb.logstart = xint(2);

  #ifdef SNU
  printf(
    "nmeta %d (log %d, FAT %d, inode %d) data %d total %d\n",
    nmeta, nlog, nfat, ninodeblocks, nblocks, FSSIZE);
  #else
  printf(
    "nmeta %d (boot, super, log blocks %u, inode blocks %u, bitmap blocks %u) blocks %d total %d\n",
    nmeta, nlog, ninodeblocks, nbitmap, nblocks, FSSIZE);
  #endif

  #ifdef SNU
  assert(FSSIZE <= FSSIZE_MAX);
  assert(nmeta < FSSIZE);
  for (i = 0; i < nmeta; i++)
    fat[i] = FAT_RSVD;
  #endif

  freeblock = nmeta; // the first free block that we can allocate

  for (i = 0; i < FSSIZE; i++)
    wsect(i, zeroes);

  memset(buf, 0, sizeof(buf));
  memmove(buf, &sb, sizeof(sb));
  wsect(1, buf);

  rootino = ialloc(T_DIR);
  assert(rootino == ROOTINO);

  bzero(&de, sizeof(de));
  de.inum = xshort(rootino);
  strcpy(de.name, ".");
  iappend(rootino, &de, sizeof(de));

  bzero(&de, sizeof(de));
  de.inum = xshort(rootino);
  strcpy(de.name, "..");
  iappend(rootino, &de, sizeof(de));

  for (i = 2; i < argc; i++) {
    // get rid of "user/"
    char *shortname;
    if (strncmp(argv[i], "user/", 5) == 0)
      shortname = argv[i] + 5;
    else
      shortname = argv[i];

    assert(index(shortname, '/') == 0);

    if ((fd = open(argv[i], 0)) < 0)
      die(argv[i]);

    // Skip leading _ in name when writing to file system.
    // The binaries are named _rm, _cat, etc. to keep the
    // build operating system from trying to execute them
    // in place of system binaries like rm and cat.
    if (shortname[0] == '_')
      shortname += 1;

    assert(strlen(shortname) <= DIRSIZ);

    inum = ialloc(T_FILE);
    assert(inum < NINODES);

    bzero(&de, sizeof(de));
    de.inum = xshort(inum);
    strncpy(de.name, shortname, DIRSIZ);
    iappend(rootino, &de, sizeof(de));

    while ((cc = read(fd, buf, sizeof(buf))) > 0)
      iappend(inum, buf, cc);

    close(fd);
  }

  // fix size of root inode dir
  rinode(rootino, &din);
  off = xint(din.size);
  off = ((off + BSIZE - 1) / BSIZE) * BSIZE;
  din.size = xint(off);
  winode(rootino, &din);

  balloc(freeblock);

  exit(0);
}

void
wsect(uint sec, void *buf)
{
  if (lseek(fsfd, sec * BSIZE, 0) != sec * BSIZE)
    die("lseek");
  if (write(fsfd, buf, BSIZE) != BSIZE)
    die("write");
}

void
winode(uint inum, struct dinode *ip)
{
  char buf[BSIZE];
  uint bn;
  struct dinode *dip;

  bn = IBLOCK(inum, sb);
  rsect(bn, buf);
  dip = ((struct dinode *)buf) + (inum % IPB);
  *dip = *ip;
  wsect(bn, buf);
}

void
rinode(uint inum, struct dinode *ip)
{
  char buf[BSIZE];
  uint bn;
  struct dinode *dip;

  bn = IBLOCK(inum, sb);
  rsect(bn, buf);
  dip = ((struct dinode *)buf) + (inum % IPB);
  *ip = *dip;
}

void
rsect(uint sec, void *buf)
{
  if (lseek(fsfd, sec * BSIZE, 0) != sec * BSIZE)
    die("lseek");
  if (read(fsfd, buf, BSIZE) != BSIZE)
    die("read");
}

uint
ialloc(ushort type)
{
  uint inum = freeinode++;
  struct dinode din;

  bzero(&din, sizeof(din));
  din.type = xshort(type);
  din.nlink = xshort(1);
  din.size = xint(0);
  winode(inum, &din);
  return inum;
}

void
balloc(int used)
{ //최초에 balloc(freeblock) 실행
  #ifdef SNU
  /*
  [0, nmeta)       : 예약된 메타데이터
  [nmeta, used)    : 파일에 할당한 데이터 블록
  [used, FSSIZE)   : 남은 데이터 블록
  */

  ushort buf[FATPB]; //1개의 block에 들어갈 fat entry 개수 = 512개
  assert(used >= nmeta && used <= FSSIZE);

  // 1. 남은 블록들을 오름차순 free list로 연결
  for (uint b = used; b < FSSIZE; b++) {
    fat[b] = (b + 1 < FSSIZE) ? b + 1 : FAT_EOC;
  }

  // 2. free list의 시작과 길이를 설정한다.
  sb.freehead = xint(used<FSSIZE ? used : FAT_EOC);
  sb.freeblks = xint(FSSIZE - used);

  // 3. FAT를 블록 단위로 디스크에 기록한다.
  for (int i = 0; i<nfat;i++) { //nfat은 fat을 기록할 block 개수
    for (uint j = 0;j<FATPB; j++) {
      buf[j] = xshort(fat[i*FATPB + j]);
    }
    wsect(xint(sb.fatstart) + i, buf); //wsect(블록 번호, 데이터 pointer) -> 원하는 블록에 데이터를 쓴다
  }

  // 4. 최종 freehead/freeblks를 반영한 superblock을 기록한다.
  memset(buf, 0, sizeof(buf)); //buf를 다시 0으로 초기화
  memmove(buf, &sb, sizeof(sb)); //sb의 데이터를 buf로 이동 (sb가 44byte라 1024byte 맞추려)
  wsect(1, buf); //superblock 위치에 적기
  #else
  uchar buf[BSIZE];
  int i;

  printf("balloc: first %d blocks have been allocated\n", used);
  assert(used < BPB);
  bzero(buf, BSIZE);
  for (i = 0; i < used; i++) {
    buf[i / 8] = buf[i / 8] | (0x1 << (i % 8));
  }
  printf("balloc: write bitmap block at sector %d\n", sb.bmapstart);
  wsect(sb.bmapstart, buf);
  #endif
}

#define min(a, b) ((a) < (b) ? (a) : (b))

void
iappend(uint inum, void *xp, int n)
{
  char *p = (char *)xp;
  uint fbn, off, n1;
  struct dinode din;
  char buf[BSIZE];
  #ifndef SNU
  uint indirect[NINDIRECT]; //기존 경우만
  #endif
  uint x;

  rinode(inum, &din);
  off = xint(din.size);
  // printf("append inum %d at off %d sz %d\n", inum, off, n);
  while (n > 0) {
    fbn = off / BSIZE;

    #ifdef SNU
    uint prev = 0;
    x = xint(din.startblk); // start block 번호

    for (uint j = 0; j < fbn; j++) { //fbn 번째 block까지 이동
      assert(x != FAT_EOC);
      prev = x;
      x = fat[x];
    }

    if (x == FAT_EOC) {
      assert(freeblock < FSSIZE);

      x = freeblock++;
      fat[x] = FAT_EOC;

      if(prev == 0) { // 지금 넣는 게 첫 block이면
        din.startblk = xint(x);
      } else { // 아니면 앞 block에 연결
        fat[prev] = x;
      } 
    }

    #else
    assert(fbn < MAXFILE); // deFAT은 maxfile없다

    if (fbn < NDIRECT) {
      if (xint(din.addrs[fbn]) == 0) {
        din.addrs[fbn] = xint(freeblock++);
      }
      x = xint(din.addrs[fbn]);
    } else {
      if (xint(din.addrs[NDIRECT]) == 0) {
        din.addrs[NDIRECT] = xint(freeblock++);
      }
      rsect(xint(din.addrs[NDIRECT]), (char *)indirect);
      if (indirect[fbn - NDIRECT] == 0) {
        indirect[fbn - NDIRECT] = xint(freeblock++);
        wsect(xint(din.addrs[NDIRECT]), (char *)indirect);
      }
      x = xint(indirect[fbn - NDIRECT]);
    }
    #endif

    n1 = min(n, (fbn + 1) * BSIZE - off);
    rsect(x, buf);
    bcopy(p, buf + off - (fbn * BSIZE), n1);
    wsect(x, buf);
    n -= n1;
    off += n1;
    p += n1;
  }
  din.size = xint(off);
  winode(inum, &din);
}

void
die(const char *s)
{
  perror(s);
  exit(1);
}
