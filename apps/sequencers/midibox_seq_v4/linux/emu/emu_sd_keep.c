// $Id$
/*
 * Linux emulation: keep settings of MBSEQ_GC.V4 which the emulation can't use
 *
 * core/seq_file_gc.c neither reads nor writes the Ethernet/OSC settings with
 * MIOS32_FAMILY_EMULATION (ETH_*, OSC_*), and it writes BLM_SCALAR_AlwaysUseFts
 * without reading it (so the default value would be stored). Saving the
 * global config in the emulation would therefore lose these settings of an
 * SD card that comes from the hardware.
 *
 * When /MBSEQ_GC.V4 is opened with truncation, its lines with these keys are
 * kept; when the file is closed, they replace the lines the firmware wrote
 * for the same keys (or are inserted where the firmware writes them).
 * core/ stays unmodified.
 */

#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "emu_sd.h"

#define GC_FILE "MBSEQ_GC.V4"
#define MAX_KEPT_LINES 256
#define MAX_LINE 256

static pthread_mutex_t keep_mutex = PTHREAD_MUTEX_INITIALIZER;
static char kept_host_path[PATH_MAX]; // empty: nothing kept
static char *kept_lines[MAX_KEPT_LINES];
static int num_kept_lines;

static int is_kept_key(const char *key)
{
  return strncmp(key, "ETH_", 4) == 0 || strncmp(key, "OSC_", 4) == 0 ||
         strcmp(key, "BLM_SCALAR_AlwaysUseFts") == 0;
}

// first word of a line (without line ending)
static void line_key(const char *line, char *key, size_t size)
{
  size_t n = strcspn(line, " \t\r\n");
  if( n >= size )
    n = size - 1;
  memcpy(key, line, n);
  key[n] = 0;
}

static void kept_clear(void)
{
  for(int i=0; i<num_kept_lines; ++i)
    free(kept_lines[i]);
  num_kept_lines = 0;
  kept_host_path[0] = 0;
}

static int is_gc_file(const char *sd_path)
{
  while( *sd_path == '/' || *sd_path == '\\' )
    ++sd_path;
  return strcasecmp(sd_path, GC_FILE) == 0;
}

void EMU_SD_KeepBeforeTruncate(const char *sd_path, const char *host_path)
{
  if( !is_gc_file(sd_path) )
    return;

  pthread_mutex_lock(&keep_mutex);
  kept_clear();

  FILE *f = fopen(host_path, "r");
  if( f ) {
    char line[MAX_LINE], key[64];
    while( fgets(line, sizeof(line), f) && num_kept_lines < MAX_KEPT_LINES ) {
      line_key(line, key, sizeof(key));
      if( is_kept_key(key) ) {
        line[strcspn(line, "\r\n")] = 0;
        if( (kept_lines[num_kept_lines] = strdup(line)) )
          ++num_kept_lines;
      }
    }
    fclose(f);
  }

  if( num_kept_lines )
    snprintf(kept_host_path, sizeof(kept_host_path), "%s", host_path);
  pthread_mutex_unlock(&keep_mutex);
}

static int key_is_kept(const char *key)
{
  char k[64];
  for(int i=0; i<num_kept_lines; ++i) {
    line_key(kept_lines[i], k, sizeof(k));
    if( strcmp(k, key) == 0 )
      return 1;
  }
  return 0;
}

void EMU_SD_KeepAfterClose(const char *host_path)
{
  pthread_mutex_lock(&keep_mutex);
  if( !kept_host_path[0] || strcmp(kept_host_path, host_path) != 0 ) {
    pthread_mutex_unlock(&keep_mutex);
    return;
  }

  char tmp_path[PATH_MAX + 8];
  snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", host_path);

  FILE *in = fopen(host_path, "r");
  FILE *out = in ? fopen(tmp_path, "w") : NULL;
  if( in && out ) {
    char line[MAX_LINE], key[64];
    int inserted = 0;
    int after_blm_port = 0; // insertion point if no line has to be replaced

    while( fgets(line, sizeof(line), in) ) {
      line_key(line, key, sizeof(key));

      if( after_blm_port && !inserted && !is_kept_key(key) ) {
        for(int i=0; i<num_kept_lines; ++i)
          fprintf(out, "%s\n", kept_lines[i]);
        inserted = 1;
      }
      after_blm_port = 0;

      if( is_kept_key(key) && key_is_kept(key) ) {
        // replaced by the kept lines (all of them at the first replaced line)
        if( !inserted ) {
          for(int i=0; i<num_kept_lines; ++i)
            fprintf(out, "%s\n", kept_lines[i]);
          inserted = 1;
        }
        continue;
      }

      fputs(line, out);
      if( strcmp(key, "BLM_SCALAR_Port") == 0 || strcmp(key, "BLM_SCALAR_AlwaysUseFts") == 0 )
        after_blm_port = 1;
    }

    if( !inserted )
      for(int i=0; i<num_kept_lines; ++i)
        fprintf(out, "%s\n", kept_lines[i]);

    int ok = !ferror(in);
    fclose(in);
    in = NULL;
    if( fclose(out) != 0 )
      ok = 0;
    out = NULL;
    if( !ok || rename(tmp_path, host_path) != 0 ) {
      fprintf(stderr, "WARNING: SD: couldn't keep the Ethernet/OSC settings of %s\n", GC_FILE);
      remove(tmp_path);
    }
  }
  if( in )
    fclose(in);
  if( out ) {
    fclose(out);
    remove(tmp_path);
  }

  kept_clear();
  pthread_mutex_unlock(&keep_mutex);
}
