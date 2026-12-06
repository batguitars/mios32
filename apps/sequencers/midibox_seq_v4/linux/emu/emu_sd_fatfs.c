// $Id$
/*
 * Linux emulation: FatFs API on top of a host directory
 *
 * Replaces modules/fatfs/src/ff.c (which is not compiled), port of
 * ../../macos/Classes/FATFS_Wrapper.m with these changes:
 *
 *  - modules/file never closes files which were opened for reading (it
 *    stores FIL fields in a file_t and "re-opens" from there later). The
 *    MacOS wrapper kept a FILE* per f_open() and leaked one descriptor per
 *    file read. Here a FIL only refers to an entry of a handle table (path
 *    + access mode); the host file is opened for each read/write operation
 *    and the position is taken from FIL.fptr, as FILE_ReadReOpen() expects.
 *    Handles are recycled least-recently-used; a stale FIL is detected via a
 *    generation counter and gets FR_INVALID_OBJECT instead of another file.
 *  - reads are served from a 4 kB block buffer per handle (the firmware
 *    reads its text files byte by byte: opening the host file for each
 *    byte took 0.3 ms on a network share, 5.7 s for MBSEQ_HW.V4). Like the
 *    sector buffer of FatFs; dropped when the emulation writes, truncates
 *    or deletes the file, and when it is opened again after a change on
 *    the host (size or modification time). The firmware doesn't close the
 *    files it reads (handles stay in use), so at most MAX_READ_BUFFERS
 *    buffers are kept: the one of the least recently used handle is
 *    dropped (its next read fills it again).
 *  - FA_CREATE_ALWAYS truncates, FA_CREATE_NEW fails on existing files,
 *    f_read() at EOF returns FR_OK with 0 bytes, end of f_readdir() is
 *    signalled with an empty name (all as FatFs does)
 *  - case insensitive paths, 8.3 names, no escape from the SD directory
 *    (see emu_sd_posix.c)
 *  - saving MBSEQ_GC.V4 keeps the Ethernet/OSC settings (emu_sd_keep.c)
 */

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

#include <mios32.h>
#include <ff.h>
#include <diskio.h>

#include "emu_sd.h"

// The firmware doesn't close files it has read (modules/file reopens them
// later with FILE_ReadReOpen()), so a handle must stay valid as long as
// possible: the table grows instead of recycling entries. A FIL refers to
// an entry by index + generation (16 bits each, in FIL.dir_ptr); only when
// all 65535 entries are in use the least recently used one is recycled.
#define MIN_HANDLES 256
#define MAX_HANDLES 0xffff

#define READ_BLOCK 4096
#define MAX_READ_BUFFERS 64 // 256 kB

typedef struct {
  char *path;
  u8 in_use;
  u8 writable;
  u16 gen;
  unsigned long last_use;
  // read buffer (NULL: empty): buf_len bytes of the file from buf_pos on,
  // valid for the file with this size and modification time
  u8 *buf;
  DWORD buf_pos;
  UINT buf_len;
  off_t st_size;
  struct timespec st_mtim;
} emu_handle_t;

static emu_handle_t *handles;   // only accessed with handle_mutex taken
static int num_handles;
static unsigned long handle_use_ctr;
static int num_read_buffers;    // handles with a read buffer
static pthread_mutex_t handle_mutex = PTHREAD_MUTEX_INITIALIZER;

static FATFS *mounted_fs;


/////////////////////////////////////////////////////////////////////////////
// handle <-> FIL.dir_ptr
/////////////////////////////////////////////////////////////////////////////
static void handle_store(FIL *fp, int ix, u16 gen)
{
  fp->dir_ptr = (BYTE *)(uintptr_t)(((uintptr_t)gen << 16) | (uintptr_t)(ix + 1));
}

// copies the host path of the FIL into path; returns handle index or -1
static int handle_get(FIL *fp, char *path, int *writable)
{
  uintptr_t v = (uintptr_t)fp->dir_ptr;
  int ix = (int)(v & 0xffff) - 1;
  u16 gen = (u16)(v >> 16);
  int status = -1;

  pthread_mutex_lock(&handle_mutex);
  if( ix >= 0 && ix < num_handles && handles[ix].in_use && handles[ix].gen == gen ) {
    snprintf(path, PATH_MAX, "%s", handles[ix].path);
    *writable = handles[ix].writable;
    handles[ix].last_use = ++handle_use_ctr;
    status = ix;
  }
  pthread_mutex_unlock(&handle_mutex);

  return status;
}

static void buf_drop(emu_handle_t *h);

// returns the index (and generation in *gen), or -1 if out of memory
static int handle_alloc(const char *path, int writable, u16 *gen)
{
  int i, ix = -1;

  pthread_mutex_lock(&handle_mutex);

  // same file + mode: share the entry (the position is stored in FIL)
  for(i=0; i<num_handles; ++i)
    if( handles[i].in_use && handles[i].writable == writable && strcmp(handles[i].path, path) == 0 ) {
      ix = i;
      break;
    }

  if( ix < 0 ) {
    for(i=0; i<num_handles; ++i)
      if( !handles[i].in_use ) {
        ix = i;
        break;
      }
  }

  if( ix < 0 && num_handles < MAX_HANDLES ) { // grow
    int n = num_handles ? num_handles * 2 : MIN_HANDLES;
    if( n > MAX_HANDLES )
      n = MAX_HANDLES;
    emu_handle_t *h = realloc(handles, (size_t)n * sizeof(emu_handle_t));
    if( h )
      handles = h;
    if( h && n > num_handles ) { // (always: num_handles < MAX_HANDLES)
      memset(&h[num_handles], 0, (size_t)(n - num_handles) * sizeof(emu_handle_t));
      ix = num_handles;
      num_handles = n;
    }
  }

  if( ix < 0 && num_handles ) { // all in use: recycle least recently used handle
    ix = 0;
    for(i=1; i<num_handles; ++i)
      if( handles[i].last_use < handles[ix].last_use )
        ix = i;
  }

  if( ix >= 0 ) {
    if( !handles[ix].in_use || strcmp(handles[ix].path, path) != 0 || handles[ix].writable != writable ) {
      char *p = strdup(path);
      if( !p ) {
        pthread_mutex_unlock(&handle_mutex);
        return -1;
      }
      ++handles[ix].gen; // invalidates FILs which still refer to the previous file
      buf_drop(&handles[ix]);
      free(handles[ix].path);
      handles[ix].path = p;
      handles[ix].writable = writable;
      handles[ix].in_use = 1;
    }
    handles[ix].last_use = ++handle_use_ctr;
    *gen = handles[ix].gen;
  }

  pthread_mutex_unlock(&handle_mutex);

  return ix;
}

static void buf_drop(emu_handle_t *h) // handle_mutex taken
{
  if( h->buf )
    --num_read_buffers;
  free(h->buf);
  h->buf = NULL;
  h->buf_len = 0;
}

int EMU_SD_ReadBuffersGet(void)
{
  pthread_mutex_lock(&handle_mutex);
  int n = num_read_buffers;
  pthread_mutex_unlock(&handle_mutex);
  return n;
}

static void handle_free(int ix)
{
  pthread_mutex_lock(&handle_mutex);
  handles[ix].in_use = 0;
  ++handles[ix].gen;
  buf_drop(&handles[ix]);
  pthread_mutex_unlock(&handle_mutex);
}

// the emulation changes the file: drop the read buffers of all its handles
static void buf_invalidate_path(const char *path)
{
  pthread_mutex_lock(&handle_mutex);
  for(int i=0; i<num_handles; ++i)
    if( handles[i].buf && handles[i].path && strcmp(handles[i].path, path) == 0 )
      buf_drop(&handles[i]);
  pthread_mutex_unlock(&handle_mutex);
}

// on f_open(): drop the read buffer if the file has changed on the host
static void buf_check_stat(int ix, const struct stat *st)
{
  pthread_mutex_lock(&handle_mutex);
  emu_handle_t *h = &handles[ix];
  if( h->buf && (h->st_size != st->st_size ||
                 h->st_mtim.tv_sec != st->st_mtim.tv_sec || h->st_mtim.tv_nsec != st->st_mtim.tv_nsec) )
    buf_drop(h);
  h->st_size = st->st_size;
  h->st_mtim = st->st_mtim;
  pthread_mutex_unlock(&handle_mutex);
}

// copies from the read buffer if [pos, pos+len) is in it; returns 1 if so
static int buf_read(int ix, u16 gen, DWORD pos, void *dst, UINT len)
{
  int ok = 0;
  pthread_mutex_lock(&handle_mutex);
  emu_handle_t *h = &handles[ix];
  if( h->in_use && h->gen == gen && h->buf && pos >= h->buf_pos && pos - h->buf_pos <= h->buf_len &&
      len <= h->buf_len - (pos - h->buf_pos) ) {
    memcpy(dst, h->buf + (pos - h->buf_pos), len);
    h->last_use = ++handle_use_ctr;
    ok = 1;
  }
  pthread_mutex_unlock(&handle_mutex);
  return ok;
}

// stores a block read from the host (unless the handle changed meanwhile)
static void buf_store(int ix, u16 gen, DWORD pos, const u8 *data, UINT len)
{
  u8 *b = malloc(READ_BLOCK);
  if( !b )
    return;
  memcpy(b, data, len);
  pthread_mutex_lock(&handle_mutex);
  emu_handle_t *h = &handles[ix];
  if( h->in_use && h->gen == gen ) {
    buf_drop(h);
    // limit: drop the buffer of the least recently used other handle
    if( num_read_buffers >= MAX_READ_BUFFERS ) {
      emu_handle_t *lru = NULL;
      for(int i=0; i<num_handles; ++i)
        if( handles[i].buf && (!lru || handles[i].last_use < lru->last_use) )
          lru = &handles[i];
      if( lru )
        buf_drop(lru);
    }
    h->buf = b;
    h->buf_pos = pos;
    h->buf_len = len;
    ++num_read_buffers;
    b = NULL;
  }
  pthread_mutex_unlock(&handle_mutex);
  free(b);
}


static FRESULT errno_to_fresult(int err)
{
  switch( err ) {
  case ENOENT:  return FR_NO_FILE;
  case ENOTDIR: return FR_NO_PATH;
  case EEXIST:  return FR_EXIST;
  case EACCES:
  case EPERM:
  case EISDIR:
  case ENOTEMPTY: return FR_DENIED;
  case EROFS:   return FR_WRITE_PROTECTED;
  case ENAMETOOLONG: return FR_INVALID_NAME;
  default:      return FR_DISK_ERR;
  }
}

// Test knob: EMU_SD_DELAY_US=n (or EMU_SD_DelaySet()) delays each access to
// the host file system by n uS, like a slow SD Card or network share
// (opening a file on a virtiofs share takes ~300 uS)
static atomic_long sd_delay_us;

__attribute__((constructor))
static void sd_delay_init(void)
{
  const char *e = getenv("EMU_SD_DELAY_US");
  atomic_store(&sd_delay_us, (e && e[0]) ? atol(e) : 0);
}

void EMU_SD_DelaySet(long us)
{
  atomic_store(&sd_delay_us, us);
}

static void sd_delay(void)
{
  long us = atomic_load(&sd_delay_us);
  if( us > 0 ) {
    struct timespec t = { us / 1000000, (us % 1000000) * 1000 };
    nanosleep(&t, NULL);
  }
}

static FRESULT resolve(const XCHAR *path, char *host_path)
{
  sd_delay();
  if( !EMU_SD_Available() )
    return FR_NOT_READY;
  if( EMU_SD_PathResolve(path, host_path, PATH_MAX) < 0 )
    return FR_INVALID_NAME;
  return FR_OK;
}


/////////////////////////////////////////////////////////////////////////////
// Mount: the "volume" reports 32 kB clusters
/////////////////////////////////////////////////////////////////////////////
#define EMU_SECTORS_PER_CLUSTER 64

FRESULT f_mount(BYTE vol, FATFS *fs)
{
  unsigned long long total, free_bytes;
  unsigned long long clusters;

  if( vol >= _DRIVES )
    return FR_INVALID_DRIVE;

  mounted_fs = fs;
  if( fs == NULL )
    return FR_OK; // unmount

  memset(fs, 0, sizeof(FATFS));
  if( !EMU_SD_Available() )
    return FR_OK; // like FatFs: mounting is lazy, access fails later

  fs->fs_type = 3; // FS_FAT32
  fs->drive = 0;
  fs->csize = EMU_SECTORS_PER_CLUSTER;
  fs->n_fats = 1;
  fs->id = 1;

  if( EMU_SD_SpaceGet(&total, &free_bytes) < 0 )
    total = 0;
  clusters = total / (EMU_SECTORS_PER_CLUSTER * 512);
  if( clusters > 0x0ffffff5 )
    clusters = 0x0ffffff5;
  fs->max_clust = (DWORD)clusters + 2;

  return FR_OK;
}


/////////////////////////////////////////////////////////////////////////////
// Files
/////////////////////////////////////////////////////////////////////////////
FRESULT f_open(FIL *fp, const XCHAR *path, BYTE mode)
{
  char host_path[PATH_MAX];
  struct stat st;
  FRESULT res;
  int exists, ix;
  FILE *f;

  memset(fp, 0, sizeof(FIL));
  if( (res = resolve(path, host_path)) != FR_OK )
    return res;

  exists = (stat(host_path, &st) == 0);
  if( exists && S_ISDIR(st.st_mode) )
    return FR_NO_FILE;

  if( mode & FA_WRITE ) {
    if( (mode & FA_CREATE_NEW) && exists )
      return FR_EXIST;

    if( (mode & (FA_CREATE_NEW | FA_CREATE_ALWAYS)) ) {
      if( exists )
        EMU_SD_KeepBeforeTruncate(path, host_path);
      buf_invalidate_path(host_path);
      if( (f = fopen(host_path, "w")) == NULL ) // create or truncate
        return errno_to_fresult(errno);
      fclose(f);
    } else if( !exists ) {
      if( !(mode & FA_OPEN_ALWAYS) )
        return FR_NO_FILE;
      if( (f = fopen(host_path, "w")) == NULL )
        return errno_to_fresult(errno);
      fclose(f);
    } else if( access(host_path, W_OK) < 0 ) {
      return FR_DENIED;
    }
  } else {
    if( !exists )
      return FR_NO_FILE;
    if( access(host_path, R_OK) < 0 )
      return FR_DENIED;
  }

  if( stat(host_path, &st) < 0 )
    return errno_to_fresult(errno);

  u16 gen;
  if( (ix = handle_alloc(host_path, (mode & FA_WRITE) ? 1 : 0, &gen)) < 0 )
    return FR_INT_ERR; // out of memory

  fp->fs = mounted_fs;
  fp->id = mounted_fs ? mounted_fs->id : 0;
  fp->flag = mode & (FA_READ | FA_WRITE);
  fp->fptr = 0;
  fp->fsize = (DWORD)st.st_size;
  handle_store(fp, ix, gen);
  buf_check_stat(ix, &st);

  return FR_OK;
}


FRESULT f_read(FIL *fp, void *buff, UINT btr, UINT *br)
{
  char host_path[PATH_MAX];
  int writable;
  FILE *f;
  size_t n;

  *br = 0;
  int ix = handle_get(fp, host_path, &writable);
  if( ix < 0 )
    return FR_INVALID_OBJECT;
  if( !(fp->flag & FA_READ) )
    return FR_DENIED;
  u16 gen = (u16)((uintptr_t)fp->dir_ptr >> 16);

  // small reads: from the read buffer (filled with a whole block)
  if( btr <= READ_BLOCK && buf_read(ix, gen, fp->fptr, buff, btr) ) {
    fp->fptr += (DWORD)btr;
    *br = btr;
    return FR_OK;
  }

  sd_delay();
  if( (f = fopen(host_path, "rb")) == NULL )
    return errno_to_fresult(errno);
  if( fseek(f, (long)fp->fptr, SEEK_SET) < 0 ) {
    fclose(f);
    return FR_DISK_ERR;
  }
  if( btr < READ_BLOCK ) {
    u8 block[READ_BLOCK];
    size_t got = fread(block, 1, READ_BLOCK, f);
    if( got < READ_BLOCK && ferror(f) ) {
      fclose(f);
      return FR_DISK_ERR;
    }
    fclose(f);
    buf_store(ix, gen, fp->fptr, block, (UINT)got);
    n = (got < btr) ? got : btr; // less at the end of the file
    memcpy(buff, block, n);
  } else {
    n = fread(buff, 1, btr, f);
    if( n < btr && ferror(f) ) {
      fclose(f);
      return FR_DISK_ERR;
    }
    fclose(f);
  }

  fp->fptr += (DWORD)n;
  *br = (UINT)n;
  return FR_OK;
}


FRESULT f_write(FIL *fp, const void *buff, UINT btw, UINT *bw)
{
  char host_path[PATH_MAX];
  int writable;
  FILE *f;
  size_t n;

  *bw = 0;
  if( handle_get(fp, host_path, &writable) < 0 )
    return FR_INVALID_OBJECT;
  if( !(fp->flag & FA_WRITE) || !writable )
    return FR_DENIED;

  buf_invalidate_path(host_path);
  sd_delay();
  if( (f = fopen(host_path, "r+b")) == NULL )
    return errno_to_fresult(errno);
  if( fseek(f, (long)fp->fptr, SEEK_SET) < 0 ) {
    fclose(f);
    return FR_DISK_ERR;
  }
  n = fwrite(buff, 1, btw, f);
  if( fclose(f) != 0 || n < btw ) {
    fp->fptr += (DWORD)n;
    *bw = (UINT)n;
    return FR_DISK_ERR;
  }

  fp->fptr += (DWORD)n;
  if( fp->fptr > fp->fsize )
    fp->fsize = fp->fptr;
  *bw = (UINT)n;
  return FR_OK;
}


FRESULT f_lseek(FIL *fp, DWORD ofs)
{
  char host_path[PATH_MAX];
  int writable;

  if( handle_get(fp, host_path, &writable) < 0 )
    return FR_INVALID_OBJECT;

  if( ofs > fp->fsize ) {
    if( !(fp->flag & FA_WRITE) ) {
      ofs = fp->fsize; // like FatFs: clipped in read mode
    } else {
      buf_invalidate_path(host_path);
      if( truncate(host_path, (off_t)ofs) < 0 ) // FatFs extends the file
        return errno_to_fresult(errno);
      fp->fsize = ofs;
    }
  }

  fp->fptr = ofs;
  return FR_OK;
}


FRESULT f_sync(FIL *fp)
{
  // every write operation is already completed on the host
  return FR_OK;
}


FRESULT f_close(FIL *fp)
{
  char host_path[PATH_MAX];
  int writable;
  int ix;

  if( (ix = handle_get(fp, host_path, &writable)) < 0 )
    return FR_INVALID_OBJECT;

  handle_free(ix);
  fp->dir_ptr = NULL;
  fp->fs = NULL;
  if( writable ) {
    EMU_SD_KeepAfterClose(host_path); // may rewrite the file
    buf_invalidate_path(host_path);
  }
  return FR_OK;
}


/////////////////////////////////////////////////////////////////////////////
// Directories
/////////////////////////////////////////////////////////////////////////////
FRESULT f_opendir(DIR *dj, const XCHAR *path)
{
  char host_path[PATH_MAX];
  FRESULT res;

  if( (res = resolve(path, host_path)) != FR_OK )
    return res;

  switch( EMU_SD_DirOpen(dj, host_path) ) {
  case 0:  break;
  case -2: return FR_NO_PATH;
  default: return FR_NO_PATH;
  }

  dj->fs = mounted_fs;
  dj->id = mounted_fs ? mounted_fs->id : 0;
  dj->index = 0;
  return FR_OK;
}


FRESULT f_readdir(DIR *dj, FILINFO *fno)
{
  emu_sd_dirent_t ent;

  memset(fno, 0, sizeof(FILINFO));

  switch( EMU_SD_DirRead(dj, &ent) ) {
  case 1:
    strcpy(fno->fname, ent.name);
    fno->fsize = ent.size;
    fno->fdate = ent.fdate;
    fno->ftime = ent.ftime;
    fno->fattrib = (ent.is_dir ? AM_DIR : AM_ARC) | (ent.read_only ? AM_RDO : 0);
    ++dj->index;
    return FR_OK;

  case 0:
    fno->fname[0] = 0; // end of directory
    return FR_OK;

  default:
    return FR_INVALID_OBJECT;
  }
}


FRESULT f_mkdir(const XCHAR *path)
{
  char host_path[PATH_MAX];
  FRESULT res;

  if( (res = resolve(path, host_path)) != FR_OK )
    return res;

  if( mkdir(host_path, 0755) < 0 )
    return (errno == ENOENT) ? FR_NO_PATH : errno_to_fresult(errno);

  return FR_OK;
}


FRESULT f_unlink(const XCHAR *path)
{
  char host_path[PATH_MAX];
  struct stat st;
  FRESULT res;

  if( (res = resolve(path, host_path)) != FR_OK )
    return res;

  if( stat(host_path, &st) < 0 )
    return FR_NO_FILE;

  // like FatFs: only files and empty directories can be removed
  buf_invalidate_path(host_path);
  if( (S_ISDIR(st.st_mode) ? rmdir(host_path) : unlink(host_path)) < 0 )
    return errno_to_fresult(errno);

  return FR_OK;
}


FRESULT f_getfree(const XCHAR *drv, DWORD *nclst, FATFS **fatfs)
{
  unsigned long long total, free_bytes;
  const unsigned long long cluster_bytes = EMU_SECTORS_PER_CLUSTER * 512;

  if( !EMU_SD_Available() || EMU_SD_SpaceGet(&total, &free_bytes) < 0 )
    return FR_NOT_READY;

  // the firmware computes the number of free bytes in an u32
  if( free_bytes > 0xffffffffULL - cluster_bytes )
    free_bytes = 0xffffffffULL - cluster_bytes;

  *nclst = (DWORD)(free_bytes / cluster_bytes);
  if( fatfs )
    *fatfs = mounted_fs;
  return FR_OK;
}


/////////////////////////////////////////////////////////////////////////////
// Sector access: there are no sectors. FILE_ReadReOpen() reloads its
// sector buffer, which isn't used by this implementation.
/////////////////////////////////////////////////////////////////////////////
DRESULT disk_read(BYTE drv, BYTE *buff, DWORD sector, BYTE count)
{
  memset(buff, 0, (size_t)count * 512);
  return RES_OK;
}


/////////////////////////////////////////////////////////////////////////////
// MIOS32_SDCARD
/////////////////////////////////////////////////////////////////////////////
s32 MIOS32_SDCARD_Init(u32 mode)                     { return 0; }
s32 MIOS32_SDCARD_PowerOn(void)                      { return EMU_SD_Available() ? 0 : -1; }
s32 MIOS32_SDCARD_PowerOff(void)                     { return 0; }
s32 MIOS32_SDCARD_CheckAvailable(u8 was_available)   { return EMU_SD_Available(); }
s32 MIOS32_SDCARD_CIDRead(mios32_sdcard_cid_t *cid)  { return -1; } // no card registers
s32 MIOS32_SDCARD_CSDRead(mios32_sdcard_csd_t *csd)  { return -1; }
