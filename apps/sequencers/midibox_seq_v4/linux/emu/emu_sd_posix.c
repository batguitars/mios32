// $Id$
/*
 * Linux emulation: host side of the emulated SD Card (POSIX only)
 *
 * A host directory acts as the SD Card. This file must not include ff.h,
 * since the FatFs "DIR" type clashes with the POSIX one; the FatFs API
 * itself is implemented in emu_sd_fatfs.c on top of these helpers.
 *
 * Differences to a real FAT volume which are handled here:
 *  - FAT is case insensitive, Linux file systems are not: every path
 *    component is matched case insensitively against existing entries
 *    (a card copied with Linux' vfat "shortname=lower" has lower case names)
 *  - FatFs is configured without long file names (_USE_LFN 0): directory
 *    listings only contain names which fit into 8.3, upper case
 *  - ".." and absolute host paths can't escape the SD Card directory, and
 *    neither can symbolic links (a FAT volume has none): paths through a
 *    symlink below the SD Card directory are refused, and listings don't
 *    show symlinks. The SD Card directory itself may be a symlink.
 */

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>

#include "emu_sd.h"

static char sd_root[PATH_MAX];   // empty: no SD Card
static pthread_mutex_t sd_mutex = PTHREAD_MUTEX_INITIALIZER;


/////////////////////////////////////////////////////////////////////////////
// SD Card root directory
/////////////////////////////////////////////////////////////////////////////
int EMU_SD_RootSet(const char *path)
{
  struct stat st;

  if( path == NULL ) {
    sd_root[0] = 0;
    return 0;
  }

  if( stat(path, &st) < 0 || !S_ISDIR(st.st_mode) )
    return -1;

  if( realpath(path, sd_root) == NULL ) {
    sd_root[0] = 0;
    return -1;
  }

  return 0;
}

const char *EMU_SD_RootGet(void)
{
  return sd_root[0] ? sd_root : NULL;
}

int EMU_SD_Available(void)
{
  struct stat st;
  return sd_root[0] && stat(sd_root, &st) == 0 && S_ISDIR(st.st_mode);
}


/////////////////////////////////////////////////////////////////////////////
// Path resolution: FAT path -> host path
// Returns 0 on success, -1 if the path is invalid (e.g. contains "..")
// Components which don't exist (yet) are taken over as given, so that new
// files/directories can be created.
/////////////////////////////////////////////////////////////////////////////
int EMU_SD_PathResolve(const char *fat_path, char *host_path, size_t size)
{
  char component[256];
  size_t len;

  if( !sd_root[0] )
    return -1;

  // skip optional drive prefix ("0:")
  if( isdigit((unsigned char)fat_path[0]) && fat_path[1] == ':' )
    fat_path += 2;

  if( snprintf(host_path, size, "%s", sd_root) >= (int)size )
    return -1;
  len = strlen(host_path);

  while( *fat_path ) {
    const char *end;
    size_t clen;

    while( *fat_path == '/' || *fat_path == '\\' )
      ++fat_path;
    if( !*fat_path )
      break;

    for(end=fat_path; *end && *end != '/' && *end != '\\'; ++end);
    clen = end - fat_path;
    if( clen >= sizeof(component) )
      return -1;
    memcpy(component, fat_path, clen);
    component[clen] = 0;
    fat_path = end;

    if( strcmp(component, ".") == 0 )
      continue;
    if( strcmp(component, "..") == 0 )
      return -1; // never leave the SD Card directory

    // case insensitive lookup in the current directory
    {
      DIR *d = opendir(host_path);
      if( d ) {
        struct dirent *de;
        while( (de = readdir(d)) != NULL ) {
          if( strcasecmp(de->d_name, component) == 0 ) {
            strcpy(component, de->d_name);
            break;
          }
        }
        closedir(d);
      }
    }

    if( len + 1 + strlen(component) >= size )
      return -1;
    host_path[len++] = '/';
    strcpy(host_path + len, component);
    len += strlen(component);

    // symlinks could lead out of the SD Card directory
    struct stat st;
    if( lstat(host_path, &st) == 0 && S_ISLNK(st.st_mode) )
      return -1;
  }

  return 0;
}


/////////////////////////////////////////////////////////////////////////////
// FAT date/time format
/////////////////////////////////////////////////////////////////////////////
static void fat_datetime(time_t t, unsigned short *fdate, unsigned short *ftime)
{
  struct tm tm;
  localtime_r(&t, &tm);
  if( tm.tm_year < 80 ) { // FAT can't store dates before 1980
    *fdate = (0 << 9) | (1 << 5) | 1;
    *ftime = 0;
    return;
  }
  *fdate = (unsigned short)(((tm.tm_year - 80) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);
  *ftime = (unsigned short)((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2));
}


/////////////////////////////////////////////////////////////////////////////
// 8.3 name conversion (returns 0 if the name doesn't fit into 8.3)
/////////////////////////////////////////////////////////////////////////////
static int name_to_83(const char *name, char out[13])
{
  const char *dot = strrchr(name, '.');
  size_t base_len = dot ? (size_t)(dot - name) : strlen(name);
  size_t ext_len = dot ? strlen(dot + 1) : 0;
  size_t i;
  char *p = out;

  if( base_len == 0 || base_len > 8 || ext_len > 3 )
    return 0;
  if( dot && strchr(name, '.') != dot )
    return 0; // more than one dot

  for(i=0; i<base_len; ++i)
    *p++ = (char)toupper((unsigned char)name[i]);
  if( ext_len ) {
    *p++ = '.';
    for(i=0; i<ext_len; ++i)
      *p++ = (char)toupper((unsigned char)dot[1+i]);
  }
  *p = 0;
  return 1;
}


/////////////////////////////////////////////////////////////////////////////
// Directory listing
// FatFs has no f_closedir() in this version, and the firmware keeps its DIR
// objects on the stack. Listings are therefore tracked per DIR object address
// in a small table; a new f_opendir() on the same address, or the end of
// the listing, closes the previous host directory.
/////////////////////////////////////////////////////////////////////////////
#define EMU_SD_NUM_DIRS 16

typedef struct {
  const void *owner;
  DIR *dir;
  char path[PATH_MAX];
  unsigned long last_use;
} emu_dir_t;

static emu_dir_t emu_dirs[EMU_SD_NUM_DIRS];
static unsigned long emu_dir_use_ctr;

static emu_dir_t *dir_slot(const void *owner, int create)
{
  int i;
  emu_dir_t *oldest = &emu_dirs[0];

  for(i=0; i<EMU_SD_NUM_DIRS; ++i)
    if( emu_dirs[i].owner == owner )
      return &emu_dirs[i];

  if( !create )
    return NULL;

  for(i=0; i<EMU_SD_NUM_DIRS; ++i) {
    if( emu_dirs[i].owner == NULL )
      return &emu_dirs[i];
    if( emu_dirs[i].last_use < oldest->last_use )
      oldest = &emu_dirs[i];
  }

  // recycle least recently used listing
  if( oldest->dir )
    closedir(oldest->dir);
  memset(oldest, 0, sizeof(*oldest));
  return oldest;
}

int EMU_SD_DirOpen(const void *owner, const char *host_path)
{
  emu_dir_t *d;
  int status = 0;

  pthread_mutex_lock(&sd_mutex);
  d = dir_slot(owner, 1);
  if( d->dir )
    closedir(d->dir);
  memset(d, 0, sizeof(*d));

  if( (d->dir = opendir(host_path)) == NULL ) {
    status = (errno == ENOTDIR) ? -2 : -1;
  } else {
    d->owner = owner;
    d->last_use = ++emu_dir_use_ctr;
    snprintf(d->path, sizeof(d->path), "%s", host_path);
  }
  pthread_mutex_unlock(&sd_mutex);

  return status;
}

int EMU_SD_DirRead(const void *owner, emu_sd_dirent_t *ent)
{
  emu_dir_t *d;
  struct dirent *de;
  int status = 0;

  memset(ent, 0, sizeof(*ent));

  pthread_mutex_lock(&sd_mutex);
  d = dir_slot(owner, 0);
  if( d == NULL || d->dir == NULL ) {
    pthread_mutex_unlock(&sd_mutex);
    return -1;
  }
  d->last_use = ++emu_dir_use_ctr;

  while( (de = readdir(d->dir)) != NULL ) {
    char full[PATH_MAX];
    struct stat st;

    if( de->d_name[0] == '.' )
      continue; // ".", ".." and hidden files
    if( !name_to_83(de->d_name, ent->name) )
      continue; // not visible without LFN support
    if( snprintf(full, sizeof(full), "%s/%s", d->path, de->d_name) >= (int)sizeof(full) )
      continue;
    if( lstat(full, &st) < 0 || S_ISLNK(st.st_mode) )
      continue; // (symlinks can't be opened, see EMU_SD_PathResolve())

    ent->is_dir = S_ISDIR(st.st_mode);
    ent->read_only = (st.st_mode & S_IWUSR) ? 0 : 1;
    ent->size = (S_ISREG(st.st_mode) && st.st_size < 0xffffffffLL) ? (unsigned long)st.st_size : 0;
    fat_datetime(st.st_mtime, &ent->fdate, &ent->ftime);
    status = 1;
    break;
  }

  if( status == 0 ) { // end of listing
    closedir(d->dir);
    memset(d, 0, sizeof(*d));
  }
  pthread_mutex_unlock(&sd_mutex);

  return status;
}


/////////////////////////////////////////////////////////////////////////////
// Free space (FAT32 can't report more than 4 GB via the firmware's u32)
/////////////////////////////////////////////////////////////////////////////
int EMU_SD_SpaceGet(unsigned long long *total_bytes, unsigned long long *free_bytes)
{
  struct statvfs vfs;

  if( !sd_root[0] || statvfs(sd_root, &vfs) < 0 )
    return -1;

  *total_bytes = (unsigned long long)vfs.f_blocks * vfs.f_frsize;
  *free_bytes = (unsigned long long)vfs.f_bavail * vfs.f_frsize;
  return 0;
}
