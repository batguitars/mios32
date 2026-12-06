// $Id$
/*
 * Linux emulation: SD Card helpers shared by emu_sd_posix.c and
 * emu_sd_fatfs.c (must not depend on ff.h or <dirent.h>)
 */

#ifndef _EMU_SD_H
#define _EMU_SD_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  char name[13];          // 8.3 name, upper case
  unsigned char is_dir;
  unsigned char read_only;
  unsigned long size;
  unsigned short fdate;   // FAT format
  unsigned short ftime;   // FAT format
} emu_sd_dirent_t;

// set/get the host directory which acts as SD Card (NULL: no card)
extern int EMU_SD_RootSet(const char *path);
extern const char *EMU_SD_RootGet(void);
extern int EMU_SD_Available(void);

// FAT path -> host path inside the SD Card directory (case insensitive)
extern int EMU_SD_PathResolve(const char *fat_path, char *host_path, size_t size);

// directory listings, tracked per FatFs DIR object
// DirOpen: 0 ok, -1 not found, -2 not a directory
// DirRead: 1 entry returned, 0 end of listing, -1 error
extern int EMU_SD_DirOpen(const void *owner, const char *host_path);
extern int EMU_SD_DirRead(const void *owner, emu_sd_dirent_t *ent);

extern int EMU_SD_SpaceGet(unsigned long long *total_bytes, unsigned long long *free_bytes);

// emu_sd_fatfs.c: number of read buffers (for the self-test)
extern int EMU_SD_ReadBuffersGet(void);
extern void EMU_SD_DelaySet(long us);

// emu_sd_keep.c: keeps the settings of MBSEQ_GC.V4 which the emulation can't use
extern void EMU_SD_KeepBeforeTruncate(const char *sd_path, const char *host_path);
extern void EMU_SD_KeepAfterClose(const char *host_path);

#ifdef __cplusplus
}
#endif

#endif /* _EMU_SD_H */
