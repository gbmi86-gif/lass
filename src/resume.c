/* resume.c  –  binary state file for download resume */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include "resume.h"
#include "engine.h"
#include "segment.h"
#include "storage.h"

#define RESUME_MAGIC   0x49444D52u   /* 'IDMR' */
#define RESUME_VERSION 1

static void make_state_path(const char *out_path, char *state_path, int maxlen) {
    /* حداکثر maxlen-10 بایت از out_path کپی کن تا جای پسوند باشه */
    int ext_len = (int)sizeof(IDM_STATE_FILE_EXT) - 1;
    int path_max = maxlen - ext_len - 1;
    if (path_max <= 0) { state_path[0] = '\0'; return; }
    snprintf(state_path, (size_t)maxlen, "%.*s%s",
             path_max, out_path, IDM_STATE_FILE_EXT);
}

/* ======================================================
   Save
   ====================================================== */

/* Copies the current position of every segment (each under its own lock).
   Returns the number of copied segments; *out must be freed by the caller. */
static uint32_t snapshot_segments(IDM_Download *dl, IDM_ResumeSeg **out) {
    uint32_t n = 0;
    IDM_ResumeSeg *snap;
    *out = NULL;
    if (!dl || dl->num_segments == 0 || !dl->segments) return 0;
    snap = (IDM_ResumeSeg *)calloc(dl->num_segments, sizeof(IDM_ResumeSeg));
    if (!snap) return 0;
    for (uint32_t i = 0; i < dl->num_segments; i++) {
        IDM_Segment *seg = dl->segments[i];
        if (!seg) continue;
        snap[n].id    = seg->id;
        snap[n].start = seg->start;
        snap[n].end   = seg->end;
        EnterCriticalSection(&seg->lock);
        snap[n].current = seg->current;
        LeaveCriticalSection(&seg->lock);
        n++;
    }
    if (n == 0) { free(snap); return 0; }
    *out = snap;
    return n;
}

/* Writes the state to tmp_path and commits it to disk. */
static bool write_state_tmp(const char *tmp_path, const char *url, const char *out_path,
                            uint64_t total_size, const IDM_ResumeSeg *segs, uint32_t n,
                            uint64_t downloaded) {
    FILE *f;
    bool ok;
    IDM_ResumeData hdr = {0};

    f = fopen(tmp_path, "wb");
    if (!f) return false;

    hdr.magic        = RESUME_MAGIC;
    hdr.version      = RESUME_VERSION;
    hdr.num_segments = (uint16_t)n;
    hdr.total_size   = total_size;
    hdr.downloaded   = downloaded;
    /* memcpy + explicit null because src and dst have exactly the same size */
    memcpy(hdr.url,      url,      IDM_MAX_URL  - 1); hdr.url[IDM_MAX_URL-1]       = '\0';
    memcpy(hdr.out_path, out_path, IDM_MAX_PATH - 1); hdr.out_path[IDM_MAX_PATH-1] = '\0';

    ok = (fwrite(&hdr, sizeof(hdr), 1, f) == 1);
    for (uint32_t i = 0; ok && i < n; i++)
        ok = (fwrite(&segs[i], sizeof(segs[i]), 1, f) == 1);
    ok = ok && fflush(f) == 0 && _commit(_fileno(f)) == 0;
    fclose(f);
    if (!ok) DeleteFileA(tmp_path);
    return ok;
}

/* Replaces the state file by the committed tmp file in one step: a crash leaves the old or the new file. */
static bool replace_state(const char *tmp_path, const char *out_path, bool write_through) {
    char state_path[IDM_MAX_PATH];
    make_state_path(out_path, state_path, sizeof(state_path));
    if (state_path[0] == '\0') { DeleteFileA(tmp_path); return false; }
    if (!MoveFileExA(tmp_path, state_path,
                     MOVEFILE_REPLACE_EXISTING | (write_through ? MOVEFILE_WRITE_THROUGH : 0))) {
        DeleteFileA(tmp_path);
        return false;
    }
    return true;
}

static bool write_state_file(const char *url, const char *out_path, uint64_t total_size,
                             const IDM_ResumeSeg *segs, uint32_t n,
                             uint64_t downloaded, bool write_through) {
    char state_path[IDM_MAX_PATH];
    char tmp_path[IDM_MAX_PATH + 16];
    make_state_path(out_path, state_path, sizeof(state_path));
    if (state_path[0] == '\0') return false;
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", state_path);
    if (!write_state_tmp(tmp_path, url, out_path, total_size, segs, n, downloaded)) return false;
    return replace_state(tmp_path, out_path, write_through);
}

bool resume_save(IDM_Download *dl) {
    char state_path[IDM_MAX_PATH];
    IDM_ResumeSeg *snap = NULL;
    uint32_t n;
    bool ok;

    if (!dl) return false;
    make_state_path(dl->out_path, state_path, sizeof(state_path));

    /* Without segments there is nothing to continue. Saving such a state made the next
       download "complete" without any network; so the earlier file is deleted too. */
    if (dl->num_segments == 0 || !dl->segments) {
        DeleteFileA(state_path);
        return false;
    }

    /* dl->segments can be NULL between teardown and queueing again while num_segments is not
       yet zero (a real crash happened here once); snapshot_segments checks it again. */
    n = snapshot_segments(dl, &snap);
    if (n == 0) {
        DeleteFileA(state_path);
        return false;
    }
    ok = write_state_file(dl->url, dl->out_path, dl->total_size, snap, n, (uint64_t)dl->downloaded, true);
    free(snap);
    return ok;
}

bool resume_checkpoint_begin(IDM_Download *dl, IDM_CheckpointJob *job) {
    char state_path[IDM_MAX_PATH];
    if (!job) return false;
    memset(job, 0, sizeof(*job));
    if (!dl || dl->num_segments == 0 || !dl->segments) return false;
    job->downloaded = (uint64_t)dl->downloaded;
    job->n = snapshot_segments(dl, &job->segs);       /* positions first */
    if (job->n == 0) return false;
    job->data_handle  = fw_dup_handle(dl->writer);     /* then a handle to flush later */
    job->total_size   = dl->total_size;
    job->num_segments = dl->num_segments;
    job->dl_id        = dl->id;
    job->run_gen      = dl->run_gen;
    job->seg_array    = dl->segments;
    job->writer       = dl->writer;
    memcpy(job->url,      dl->url,      sizeof(job->url));      job->url[sizeof(job->url) - 1]           = '\0';
    memcpy(job->out_path, dl->out_path, sizeof(job->out_path)); job->out_path[sizeof(job->out_path) - 1] = '\0';
    make_state_path(job->out_path, state_path, sizeof(state_path));
    snprintf(job->tmp_path, sizeof(job->tmp_path), "%s.ck.tmp", state_path);
    return true;
}

uint32_t resume_checkpoint_flush(IDM_CheckpointJob *job) {
    DWORD t0, t1, t2;
    if (!job || !job->segs) return 0;
    t0 = GetTickCount();
    if (job->data_handle) FlushFileBuffers((HANDLE)job->data_handle);   /* 1: the data first */
    t1 = GetTickCount();
    /* 2: then the new state, to its own temporary file, committed to disk */
    job->tmp_ready = (job->tmp_path[0] != '\0') &&
                     write_state_tmp(job->tmp_path, job->url, job->out_path, job->total_size,
                                     job->segs, job->n, job->downloaded);
    t2 = GetTickCount();
    job->flush_ms = (uint32_t)(t1 - t0);
    job->tmp_ms   = (uint32_t)(t2 - t1);
    return job->flush_ms + job->tmp_ms;
}

bool resume_checkpoint_same(const IDM_CheckpointJob *job, const IDM_Download *dl) {
    return job && dl && job->segs &&
           dl->state == DL_DOWNLOADING &&
           dl->id == job->dl_id &&
           dl->run_gen == job->run_gen &&
           (const void *)dl->segments == job->seg_array &&
           (const void *)dl->writer == job->writer &&
           dl->num_segments == job->num_segments;
}

bool resume_checkpoint_commit(IDM_CheckpointJob *job, uint32_t *rename_ms) {
    DWORD t0 = GetTickCount();
    bool ok;
    if (rename_ms) *rename_ms = 0;
    if (!job || !job->segs || !job->tmp_ready) return false;
    ok = replace_state(job->tmp_path, job->out_path, false);   /* a rename: the tmp file is gone either way */
    job->tmp_ready = false;
    if (rename_ms) *rename_ms = (uint32_t)(GetTickCount() - t0);
    return ok;
}

void resume_checkpoint_release(IDM_CheckpointJob *job) {
    if (!job) return;
    if (job->tmp_ready && job->tmp_path[0]) DeleteFileA(job->tmp_path);   /* written but never committed */
    job->tmp_ready = false;
    if (job->data_handle) CloseHandle((HANDLE)job->data_handle);
    free(job->segs);
    job->data_handle = NULL;
    job->segs = NULL;
    job->n = 0;
}

bool resume_checkpoint(IDM_Download *dl) {
    IDM_CheckpointJob job;
    bool ok = false;
    if (!resume_checkpoint_begin(dl, &job)) { resume_checkpoint_release(&job); return false; }
    resume_checkpoint_flush(&job);
    ok = resume_checkpoint_commit(&job, NULL);
    resume_checkpoint_release(&job);
    return ok;
}

/* ======================================================
   Load  (dl->url and dl->out_path must already be set)
   ====================================================== */
bool resume_load(IDM_Download *dl) {
    if (!dl) return false;

    char state_path[IDM_MAX_PATH];
    make_state_path(dl->out_path, state_path, sizeof(state_path));

    FILE *f = fopen(state_path, "rb");
    if (!f) return false;

    IDM_ResumeData hdr;
    if (fread(&hdr, sizeof(hdr), 1, f) != 1 ||
        hdr.magic != RESUME_MAGIC          ||
        hdr.version != RESUME_VERSION) {
        fclose(f);
        return false;
    }

    /* Validate URL matches */
    if (strcmp(hdr.url, dl->url) != 0) {
        fclose(f);
        return false;
    }

    /* وضعیت بدون segment قابل ادامه نیست (نسخه‌های قبلی چنین فایلی می‌نوشتند). پاک می‌شود. */
    if (hdr.num_segments == 0) {
        fclose(f);
        DeleteFileA(state_path);
        return false;
    }

    dl->total_size   = hdr.total_size;
    dl->downloaded   = hdr.downloaded;
    dl->num_segments = hdr.num_segments;

    /* Read segment offsets */
    dl->resume_segs = (IDM_ResumeSeg *)calloc(hdr.num_segments, sizeof(IDM_ResumeSeg));
    if (!dl->resume_segs) { fclose(f); return false; }

    for (uint16_t i = 0; i < hdr.num_segments; i++) {
        if (fread(&dl->resume_segs[i], sizeof(IDM_ResumeSeg), 1, f) != 1) {
            free(dl->resume_segs);
            dl->resume_segs = NULL;
            fclose(f);
            return false;
        }
    }

    fclose(f);
    return true;
}

/* ======================================================
   Remove state file
   ====================================================== */
void resume_remove(IDM_Download *dl) {
    if (!dl) return;
    char state_path[IDM_MAX_PATH];
    char tmp_path[IDM_MAX_PATH + 8];
    make_state_path(dl->out_path, state_path, sizeof(state_path));
    DeleteFileA(state_path);
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", state_path);
    DeleteFileA(tmp_path);
    snprintf(tmp_path, sizeof(tmp_path), "%s.ck.tmp", state_path);
    DeleteFileA(tmp_path);
}
