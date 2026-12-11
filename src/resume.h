/* resume.h  –  save/load download state for resume support */
#ifndef IDM_RESUME_H
#define IDM_RESUME_H

#include "types.h"

typedef struct IDM_ResumeData {
    uint32_t magic;          /* 0x49444D52 = 'IDMR' */
    uint16_t version;        /* 1 */
    uint16_t num_segments;
    char     url[IDM_MAX_URL];
    char     out_path[IDM_MAX_PATH];
    uint64_t total_size;
    uint64_t downloaded;
    /* followed by num_segments * ResumeSegment structs */
} IDM_ResumeData;

typedef struct {
    uint32_t id;
    uint64_t start;
    uint64_t end;
    uint64_t current;     /* resume from here */
} IDM_ResumeSeg;

/* Save state to <out_path>.idmstate */
bool resume_save(IDM_Download *dl);
/* Load state from <out_path>.idmstate into dl (already constructed) */
bool resume_load(IDM_Download *dl);
/* Periodic durable checkpoint of a RUNNING download.
   Order matters: the segment positions are copied first, then the data file is flushed, then the
   state file is replaced atomically. Every byte below a saved position was written before the copy
   and is flushed afterwards, so the state never claims a byte that is not on disk. */
bool resume_checkpoint(IDM_Download *dl);
/* Same, and reports how long the two disk phases took (milliseconds; either pointer may be NULL):
   sync_ms  = flushing the data file, write_ms = writing and committing the state file.
   A checkpoint replaces the state file without WRITE_THROUGH: the new file is committed before the
   rename, so a power cut leaves the old or the new complete state, never a torn one; only the
   durability of the very newest rename is best-effort. Pause and failure saves stay write-through. */
bool resume_checkpoint_timed(IDM_Download *dl, uint32_t *sync_ms, uint32_t *write_ms);
/* Delete state file (and a leftover temporary state file) */
void resume_remove(IDM_Download *dl);

#endif /* IDM_RESUME_H */
