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
/* Periodic durable checkpoint of a RUNNING download, in three phases so that the slow one (flushing the
   data file, 50 to 150 ms measured on a real disk) can run WITHOUT the engine lock:

     begin   (engine lock held, cheap)  copy the segment positions and duplicate the data-file handle
     flush   (no lock needed)           flush the data file through the duplicate handle
     commit  (engine lock held, ~15 ms) after the caller has checked that it is still the same running
                                        download, replace the state file atomically

   Order matters: positions are copied BEFORE the flush, and every byte below a copied position was written
   before the copy, so after the flush the state never claims a byte that is not on disk. The new state file
   is committed (_commit) before the rename, so a power cut leaves the old or the new complete file. The
   rename is not write-through: only the durability of the very newest rename is best-effort. Pause and
   failure saves (resume_save) stay write-through. */
typedef struct IDM_CheckpointJob {
    IDM_ResumeSeg *segs;        /* copied positions (owned by the job) */
    uint32_t       n;           /* number of copied segments */
    uint32_t       num_segments;/* dl->num_segments at begin */
    uint64_t       downloaded;
    uint64_t       total_size;
    void          *data_handle; /* duplicate of the data-file handle, or NULL */
    char           url[IDM_MAX_URL];
    char           out_path[IDM_MAX_PATH];
    uint32_t       dl_id;       /* identity, to be re-checked under the lock before commit */
    uint32_t       run_gen;     /* dl->run_gen at begin: a later run of the same download is a different one */
    const void    *seg_array;
    const void    *writer;
} IDM_CheckpointJob;

bool     resume_checkpoint_begin(IDM_Download *dl, IDM_CheckpointJob *job);
uint32_t resume_checkpoint_flush(IDM_CheckpointJob *job);          /* returns the milliseconds spent */
/* TRUE only while it is still the same RUNNING download: state DOWNLOADING, same id, same run (run_gen),
   same segment array and writer. Call it under the engine lock, right before resume_checkpoint_commit. */
bool     resume_checkpoint_same(const IDM_CheckpointJob *job, const IDM_Download *dl);
bool     resume_checkpoint_commit(const IDM_CheckpointJob *job, uint32_t *write_ms);
void     resume_checkpoint_release(IDM_CheckpointJob *job);        /* frees the job's resources; always call */
/* All three phases in a row, for callers that hold no lock concerns */
bool     resume_checkpoint(IDM_Download *dl);
/* Delete state file (and a leftover temporary state file) */
void resume_remove(IDM_Download *dl);

#endif /* IDM_RESUME_H */
