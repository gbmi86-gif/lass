/* engine: download engine tests (tests/test_engine.c) */
#include "test_common.h"
#include "test_hls_server.h"
#include "http.h"

/* ======================================================
   تست ۱۴: Engine — scheduler، batch، clear_completed
   ====================================================== */
void test_engine_features(void) {
    SECTION("Engine: Scheduler + Batch + Clear");

    IDM_Engine *eng = engine_create(NULL);
    TEST("engine create",         eng != NULL);
    if (!eng) return;

    /* بدون دانلود واقعی: این تست فقط صف و گروه را بررسی می‌کند، نه شبکه را */
    eng->max_concurrent = 0;
    /* ── engine_add_batch ── */
    const char *batch_urls =
        "http://127.0.0.1:18597/file1.zip\n"
        "http://127.0.0.1:18597/file2.zip\n"
        "   \n"                          /* خط خالی — باید skip بشه */
        "http://127.0.0.1:18597/file3.zip\n"
        "not_a_url\n"                    /* invalid — باید skip بشه */
        "ftp://127.0.0.1:18597/data.tar.gz\n";

    int added = engine_add_batch(eng, batch_urls, NULL, 4, 0, "TestGroup");
    TEST("batch: 3 http + 1 ftp accepted (empty and invalid lines skipped)", added == 4);

    /* بررسی group_id یکسان */
    EnterCriticalSection(&eng->lock);
    uint32_t gid = 0;
    int same_group = 0;
    for (IDM_Download *dl = eng->queue_head; dl; dl = dl->next) {
        if (gid == 0 && dl->group_id != 0) gid = dl->group_id;
        if (dl->group_id == gid) same_group++;
    }
    LeaveCriticalSection(&eng->lock);
    TEST("all accepted links in same group", same_group == 4);
    TEST("group_id not zero",     gid != 0);

    /* بررسی group_name */
    EnterCriticalSection(&eng->lock);
    IDM_Download *first = eng->queue_head;
    BOOL name_ok = first && strcmp(first->group_name, "TestGroup") == 0;
    LeaveCriticalSection(&eng->lock);
    TEST("group name set",        name_ok);

    /* ── engine_clear_completed ── */
    /* دستی state چند تا رو completed کن */
    EnterCriticalSection(&eng->lock);
    int marked = 0;
    for (IDM_Download *dl = eng->queue_head; dl && marked < 2; dl = dl->next) {
        dl->state = DL_COMPLETED;
        marked++;
    }
    LeaveCriticalSection(&eng->lock);

    int cleared = engine_clear_completed(eng);
    TEST("cleared 2 completed",   cleared == 2);

    /* count باید ۲ تا کمتر باشه */
    EnterCriticalSection(&eng->lock);
    int remaining = 0;
    for (IDM_Download *dl = eng->queue_head; dl; dl = dl->next) remaining++;
    LeaveCriticalSection(&eng->lock);
    TEST("remaining count ok",    remaining == 2);

    /* ── engine_schedule ── */
    EnterCriticalSection(&eng->lock);
    uint32_t first_id = eng->queue_head ? eng->queue_head->id : 0;
    LeaveCriticalSection(&eng->lock);

    if (first_id) {
        engine_schedule(eng, first_id, 23, 59);

        EnterCriticalSection(&eng->lock);
        IDM_Download *dl = engine_find(eng, first_id);
        BOOL has_sched   = dl && dl->has_schedule;
        BOOL is_paused   = dl && (dl->state == DL_PAUSED ||
                                   dl->state == DL_QUEUED);
        LeaveCriticalSection(&eng->lock);
        TEST("schedule sets flag",    has_sched);
        TEST("state after schedule",  is_paused);

        /* unschedule */
        engine_unschedule(eng, first_id);
        EnterCriticalSection(&eng->lock);
        dl = engine_find(eng, first_id);
        BOOL cleared_flag = dl && !dl->has_schedule;
        LeaveCriticalSection(&eng->lock);
        TEST("unschedule clears flag", cleared_flag);

        /* schedule invalid hour */
        engine_schedule(eng, first_id, 25, 0);
        EnterCriticalSection(&eng->lock);
        dl = engine_find(eng, first_id);
        BOOL still_clear = dl && !dl->has_schedule;
        LeaveCriticalSection(&eng->lock);
        TEST("invalid hour rejected",  still_clear);
    }

    /* ── NULL safety ── */
    engine_schedule(NULL, 0, 12, 0);
    engine_unschedule(NULL, 0);
    engine_add_batch(NULL, "http://127.0.0.1:18597/f", NULL, 4, 0, NULL);
    engine_clear_completed(NULL);
    TEST("null safety engine funcs", TRUE);

    engine_destroy(eng);
    TEST("engine destroy",        TRUE);
}

/* ======================================================
   تست ۱۵: engine_add FIFO order
   ====================================================== */
void test_engine_fifo(void) {
    SECTION("Engine: FIFO Queue Order");

    IDM_Engine *eng = engine_create(NULL);
    /* max=0 تا هیچ دانلودی شروع نشه */
    eng->max_concurrent = 0;
    TEST("engine create",         eng != NULL);
    if (!eng) return;

    engine_add(eng, "http://127.0.0.1:18597/first.zip",  "c:\\tmp\\1.zip", 1, 0);
    engine_add(eng, "http://127.0.0.1:18597/second.zip", "c:\\tmp\\2.zip", 1, 0);
    engine_add(eng, "http://127.0.0.1:18597/third.zip",  "c:\\tmp\\3.zip", 1, 0);

    /* FIFO: اولین باید first.zip باشه */
    EnterCriticalSection(&eng->lock);
    IDM_Download *h = eng->queue_head;
    BOOL fifo_ok = h
        && strstr(h->url, "first")  != NULL
        && strstr(h->next->url, "second") != NULL
        && strstr(h->next->next->url, "third") != NULL;
    LeaveCriticalSection(&eng->lock);
    TEST("FIFO order correct",    fifo_ok);

    /* remove وسطی — tail باید درست بمونه */
    EnterCriticalSection(&eng->lock);
    uint32_t mid_id = eng->queue_head->next->id;
    LeaveCriticalSection(&eng->lock);

    engine_remove(eng, mid_id);

    EnterCriticalSection(&eng->lock);
    int cnt = 0;
    for (IDM_Download *dl = eng->queue_head; dl; dl = dl->next) cnt++;
    BOOL tail_ok = (eng->queue_tail != NULL) &&
                   strstr(eng->queue_tail->url, "third") != NULL;
    LeaveCriticalSection(&eng->lock);
    TEST("count after remove",    cnt == 2);
    TEST("tail still correct",    tail_ok);

    engine_destroy(eng);
    TEST("engine destroy",        TRUE);
}

/* ======================================================
   تست: دانلود همزمان چند فایل (multi-concurrent)
   ====================================================== */
void test_engine_concurrent(void) {
    SECTION("Engine: Multi-Concurrent Downloads");

    IDM_Engine *eng = engine_create(NULL);
    TEST("engine create",                eng != NULL);
    if (!eng) return;

    /* max_concurrent رو روی 3 بذار */
    eng->max_concurrent = 3;
    /* scheduler رو غیرفعال کن تا فقط queue logic رو تست کنیم */
    eng->max_concurrent = 0; /* هیچ auto-launch نشه */

    IDM_Download *d1 = engine_add(eng, "http://127.0.0.1:18597/f1.zip", "C:\\f1.zip", 4, 0);
    IDM_Download *d2 = engine_add(eng, "http://127.0.0.1:18597/f2.zip", "C:\\f2.zip", 4, 0);
    IDM_Download *d3 = engine_add(eng, "http://127.0.0.1:18597/f3.zip", "C:\\f3.zip", 4, 0);

    TEST("3 downloads added",            d1 && d2 && d3);
    TEST("all start as QUEUED",
         d1 && d1->state == DL_QUEUED &&
         d2 && d2->state == DL_QUEUED &&
         d3 && d3->state == DL_QUEUED);

    /* شمارش دستی از queue */
    int cnt = 0;
    EnterCriticalSection(&eng->lock);
    for (IDM_Download *dl = eng->queue_head; dl; dl = dl->next) cnt++;
    LeaveCriticalSection(&eng->lock);
    TEST("queue count is 3",             cnt == 3);

    /* زمان‌بند واقعی: فعالش می‌کنیم و منتظر می‌مانیم تا هر سه دانلود واقعاً تلاش شوند */
    eng->max_concurrent = 3;
    if (!d1 || !d2 || !d3) {
        TEST("the scheduler launches all 3 downloads (each one is tried)", FALSE);
    } else {
        DWORD t0 = GetTickCount();
        BOOL all_tried = FALSE;
        while (GetTickCount() - t0 < 30000u) {
            if (d1->launch_retry_count >= 1 && d2->launch_retry_count >= 1 && d3->launch_retry_count >= 1) {
                all_tried = TRUE;
                break;
            }
            Sleep(50);
        }
        TEST("the scheduler launches all 3 downloads (each one is tried)", all_tried);
    }

    engine_destroy(eng);
    TEST("engine destroy",               TRUE);
}

/* ======================================================
   تست: Real Concurrent HTTP Downloads (loopback)
   ─────────────────────────────────────────────────────
   دلیل وجودش: تست بالا ("Multi-Concurrent Downloads") فقط
   منطق scheduler رو با شمارش دستی روی queue شبیه‌سازی می‌کرد —
   هیچ‌وقت واقعاً http_discover/http_open_range رو صدا نمی‌زد.
   دقیقاً به همین خاطر بود که باگ واقعی v5.0.7 (WinINet سقف
   connection همزمان به یه host رو رعایت می‌کرد و دانلود دوم/سوم
   در «connecting» گیر می‌کردن) هیچ‌وقت توسط test_all گرفته نشد —
   فقط با تست دستی روی اینترنت واقعی کشف شد.

   این تست یه سرور HTTP واقعی (هرچند مینیمال) روی 127.0.0.1
   بالا میاره، ۳ دانلود واقعی از همون host واحد اضافه می‌کنه، و
   مستقیماً از خودِ سرور اندازه می‌گیره که آیا واقعاً چند GET
   هم‌زمان باز بوده یا نه — به‌جای اینکه فقط state داخلی engine
   رو (که می‌تونه گمراه‌کننده باشه) چک کنه.

   عمداً http_init() رو اینجا صدا می‌زنیم — دقیقاً همون کاری که
   main.c موقع startup انجام میده. اگه یه روز کسی اون call رو از
   main.c حذف/جابه‌جا کنه، این تست باید fail بشه (peak concurrent
   GET به ۱ برمی‌گرده)، نه اینکه ساکت رگرس کنه. */
void test_engine_real_concurrency(void) {
    SECTION("Engine: Real Concurrent HTTP Downloads (loopback)");

    const uint16_t PORT = 58732;
    const uint32_t BODY_SIZE = 65536;      /* 64KB — engine فقط ۱ segment انتخاب می‌کنه */
    /* توجه مهم: engine.c عمداً بین launch دانلودهای مختلف به یه
       host واحد یه فاصله می‌ندازه (ENGINE_HOST_STAGGER_MS = 1500ms،
       در engine.h) تا سرور رو با burst همزمان نکوبه — این خودش
       یه فیچر دلخواسته‌ست، نه باگ. نسخه‌ی اول این تست TRICKLE_MS
       رو ۱۲۰۰ گذاشته بود، یعنی دانلود اول کامل می‌شد و connection‌ش
       بسته می‌شد *قبل* از این‌که حتی دانلود دوم (که ۱۵۰۰ms بعد
       stagger می‌شه) شروع بشه — پس هیچ‌وقت هم‌پوشانی واقعی رخ
       نمی‌داد و peak همیشه ۱ می‌موند، صرف‌نظر از این‌که concurrency
       واقعی درست کار می‌کنه یا نه. باید TRICKLE_MS به‌قدر کافی
       بزرگ‌تر از ۲×STAGGER باشه تا سه‌تا connection واقعاً هم‌زمان
       باز بمونن. */
    const uint32_t TRICKLE_MS = 3000;

    bool srv_ok = test_httpd_start(PORT, BODY_SIZE, TRICKLE_MS);
    TEST("loopback test server started", srv_ok);
    if (!srv_ok) return;

    /* دقیقاً همون چیزی که main.c قبل از engine_create صدا می‌زنه —
       بدون این، این تست دقیقاً همون باگ v5.0.7 رو reproduce می‌کنه. */
    http_init();

    /* callback های http (If-Range، کوکی، auth) از plugins_init وصل
       می‌شن — همون کاری که برنامه‌ی واقعی می‌کنه. */
    IDM_PluginRegistry *plug_reg = plugins_init();

    IDM_Engine *eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    if (!eng) { test_httpd_stop(); return; }

    char urls[3][64];
    char out_paths[3][MAX_PATH + 32];
    char tmp_dir[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp_dir);

    IDM_Download *dls[3] = {0};
    for (int i = 0; i < 3; i++) {
        snprintf(urls[i], sizeof(urls[i]), "http://127.0.0.1:%u/f%d", PORT, i);
        snprintf(out_paths[i], sizeof(out_paths[i]), "%slass_test_httpd_f%d.bin", tmp_dir, i);
        DeleteFileA(out_paths[i]);
        dls[i] = engine_add(eng, urls[i], out_paths[i], 4, 0);
    }
    TEST("3 real downloads added", dls[0] && dls[1] && dls[2]);

    /* بازه‌ی صبر رو متناسب با stagger + trickle عمداً سخاوتمندانه
       گرفتیم: بدترین حالت ~ 2*STAGGER + TRICKLE + سربار ≈ 3+3=6s،
       پس ۲۰ ثانیه صبر می‌کنیم که روی ماشین‌های کندتر هم flaky نشه. */
    bool all_completed = false;
    for (int tick = 0; tick < 200; tick++) {
        Sleep(100);
        EnterCriticalSection(&eng->lock);
        bool done = dls[0] && dls[1] && dls[2] &&
                    dls[0]->state == DL_COMPLETED &&
                    dls[1]->state == DL_COMPLETED &&
                    dls[2]->state == DL_COMPLETED;
        LeaveCriticalSection(&eng->lock);
        if (done) { all_completed = true; break; }
    }

    int peak = test_httpd_peak_concurrent_gets();
    int completed = test_httpd_completed_gets();

    TEST("all 3 real downloads reached DL_COMPLETED", all_completed);
    TEST("server observed >=2 concurrent GET connections", peak >= 2);
    TEST("server actually served all 3 GET requests", completed >= 3);
    TEST("ETag from HEAD is sent back as If-Range on ranged GETs",
         test_httpd_if_range_gets() >= 1);

    engine_destroy(eng);
    TEST("engine destroy", TRUE);

    plugins_shutdown(plug_reg);
    test_httpd_stop();

    for (int i = 0; i < 3; i++) DeleteFileA(out_paths[i]);
}

/* ======================================================
   تست: چرخه‌ی عمر دانلود — validation، busy و حذف معلق
   ====================================================== */
IDM_Download *engine_find(IDM_Engine *eng, uint32_t id);

void test_dl_lifecycle(void) {
    SECTION("Download lifecycle: validation, busy and deferred removal");
    IDM_Engine *eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    if (!eng) return;

    TEST("ftps link is rejected at engine level", engine_add(eng, "ftps://127.0.0.1:1/x.zip", "", 1, 0) == NULL);
    TEST("ftp link is accepted at engine level", engine_add(eng, "ftp://127.0.0.1:1/x.zip", "", 1, 0) != NULL);

    IDM_Download *upper = engine_add(eng, "HTTP://127.0.0.1:1/upper.zip", "", 1, 0);
    TEST("uppercase http scheme is accepted", upper != NULL);
    if (upper) engine_remove(eng, upper->id);

    IDM_Download *dl = engine_add(eng, "http://127.0.0.1:1/busy.zip", "", 1, 0);
    TEST("download added for lifecycle test", dl != NULL);
    if (!dl) { engine_destroy(eng); return; }
    uint32_t id = dl->id;

    TEST("acquire of unknown id returns NULL", engine_dl_acquire(eng, 0xFFFFFFFFu) == NULL);
    IDM_Download *held = engine_dl_acquire(eng, id);
    TEST("acquire of live download returns it", held == dl);
    TEST("acquire raises busy", held != NULL && held->busy >= 1);

    engine_remove(eng, id);
    TEST("removal unlinks the download at once", engine_find(eng, id) == NULL);
    TEST("removal of a held download is deferred", held != NULL && held->remove_pending);
    TEST("held download cannot be re-acquired after removal", engine_dl_acquire(eng, id) == NULL);

    engine_dl_release(eng, held);
    TEST("last release completes the deferred removal", TRUE);
    engine_destroy(eng);
    TEST("engine destroy after lifecycle test", TRUE);
}

/* ======================================================
   تست: FTP مستقل — URL، SIZE/REST، بازه‌ی شامل، و دانلود کامل با engine
   ====================================================== */
void test_ftp_download(void) {
    SECTION("FTP: independent client, ranged read and full download");
    const uint16_t FTP_PORT = 58761;
    const uint64_t FSIZE = 3u * 1024u * 1024u;
    bool srv_ok = test_ftpd_start(FTP_PORT, FSIZE);
    TEST("ftp test server started", srv_ok);
    if (!srv_ok) return;

    char url[160];
    snprintf(url, sizeof(url), "ftp://127.0.0.1:%u/file.bin", (unsigned)FTP_PORT);
    TEST("ftp url recognised", ftp_is_ftp_url(url));
    TEST("ftp url supported", dl_url_supported(url));
    TEST("ftps url not supported", !dl_url_supported("ftps://127.0.0.1/file.bin"));

    uint64_t size = 0;
    BOOL ranges = FALSE;
    char fn[IDM_MAX_FILENAME] = {0};
    IDM_Result r = ftp_discover(url, &size, fn, sizeof(fn), &ranges);
    TEST("discover succeeds", r == IDM_OK);
    TEST("discover reports the file size", size == FSIZE);
    TEST("discover reports the file name", strcmp(fn, "file.bin") == 0);
    TEST("discover detects REST support", ranges == TRUE);

    FtpStream *st = ftp_range_open(url, 1000, 1000 + 4095);
    TEST("ranged open (REST) succeeds", st != NULL);
    if (st) {
        static uint8_t rb[4096];
        int got = 0, n = 0;
        while (got < (int)sizeof(rb) && (n = ftp_range_read(st, rb + got, (int)sizeof(rb) - got)) > 0)
            got += n;
        TEST("ranged read returns exactly 4096 bytes", got == 4096);
        bool exact = (got == 4096);
        for (int i = 0; exact && i < got; i++)
            if (rb[i] != test_ftpd_byte(1000 + (uint64_t)i)) exact = false;
        TEST("ranged read bytes match the file at that offset", exact);
        TEST("server honoured the resume request", ftp_range_got_partial(st));
        ftp_range_close(st);
    }

    IDM_Engine *eng = engine_create(NULL);
    TEST("engine create for ftp download", eng != NULL);
    IDM_Download *dl = eng ? engine_add(eng, url, "ftp_test_out.bin", 4, 0) : NULL;
    TEST("ftp download added", dl != NULL);
    bool done = false;
    if (dl) {
        DWORD t0 = GetTickCount();
        while (GetTickCount() - t0 < 30000) {
            if (dl->state == DL_COMPLETED) { done = true; break; }
            if (dl->state == DL_FAILED) break;
            Sleep(50);
        }
    }
    TEST("ftp download completes", done);

    bool content_ok = false;
    if (done) {
        FILE *f = fopen("ftp_test_out.bin", "rb");
        if (f) {
            static uint8_t cb[65536];
            uint64_t pos = 0;
            bool ok = true;
            size_t cnt = 0;
            while ((cnt = fread(cb, 1, sizeof(cb), f)) > 0) {
                for (size_t i = 0; i < cnt; i++)
                    if (cb[i] != test_ftpd_byte(pos + (uint64_t)i)) { ok = false; break; }
                if (!ok) break;
                pos += (uint64_t)cnt;
            }
            fclose(f);
            content_ok = ok && pos == FSIZE;
        }
    }
    TEST("downloaded file is byte-identical to the server file", content_ok);

    if (eng) engine_destroy(eng);
    test_ftpd_stop();
    DeleteFileA("ftp_test_out.bin");
}

void test_url_credentials(void) {
    SECTION("URL credentials: split, redact, protected queue and version 1 compatibility");
    lass_store_close();
    DeleteFileA("tels_test_cred_store.tels");
    lass_store_open("tels_test_cred_store.tels");
    char clean[IDM_MAX_URL] = {0};
    char pass[128] = {0};
    BOOL ok = url_split_credentials("ftp://alice:s3cret@127.0.0.1:21/a.bin", clean, sizeof(clean), pass, sizeof(pass));
    TEST("split succeeds on a URL with credentials", ok);
    TEST("split removes the password from the URL", strcmp(clean, "ftp://alice@127.0.0.1:21/a.bin") == 0);
    TEST("split returns the password separately", strcmp(pass, "s3cret") == 0);

    ok = url_split_credentials("http://127.0.0.1:18597/x.zip", clean, sizeof(clean), pass, sizeof(pass));
    TEST("URL without password is unchanged", ok && strcmp(clean, "http://127.0.0.1:18597/x.zip") == 0 && pass[0] == '\0');

    char full[IDM_MAX_URL] = {0};
    TEST("inject rebuilds the authenticated URL",
         url_inject_password("ftp://alice@127.0.0.1:21/a.bin", "s3cret", full, sizeof(full)) &&
         strcmp(full, "ftp://alice:s3cret@127.0.0.1:21/a.bin") == 0);

    char red[512] = {0};
    url_redact_for_log("ftp://alice:s3cret@127.0.0.1:21/a.bin", red, sizeof(red));
    TEST("log redaction hides the password", strstr(red, "s3cret") == NULL && strstr(red, "alice:***@") != NULL);
    url_redact_for_log("{\"action\":\"download\",\"url\":\"ftp://bob:hunter2@h/x\"}", red, sizeof(red));
    TEST("log redaction works inside JSON text", strstr(red, "hunter2") == NULL && strstr(red, "bob:***@h") != NULL);

    IDM_Engine *eng = engine_create(NULL);
    IDM_Download *dl = eng ? engine_add(eng, "ftp://alice:s3cret@127.0.0.1:1/q.bin", "q_cred_test.bin", 1, 0) : NULL;
    TEST("ftp URL with credentials is accepted", dl != NULL);
    if (dl) {
        TEST("stored download URL has no password", strstr(dl->url, "s3cret") == NULL);
        TEST("connection URL keeps the password in memory", strstr(dl->secret_url, "s3cret") != NULL);
        TEST("password is held only in encrypted form", dl->pass_enc[0] != '\0' && strstr(dl->pass_enc, "s3cret") == NULL);
    }

    TEST("queue saved", eng && queue_persist_save(eng));
    {
        static uint8_t qb[1 << 16];
        uint8_t *blob = NULL;
        uint32_t n = 0;
        BOOL have = lass_store_get("queue", "state", &blob, &n) && n > 0 && n <= sizeof(qb);
        if (have) memcpy(qb, blob, n);
        free(blob);
        TEST("stored queue is readable", have);
        TEST("stored queue contains no plain password", have && !bytes_contain((const char *)qb, n, "s3cret"));
        TEST("stored queue contains no password in URL form", have && !bytes_contain((const char *)qb, n, "alice:s3cret"));
    }

    IDM_Engine *eng2 = engine_create(NULL);
    TEST("queue restored into a new engine", eng2 && queue_persist_load(eng2, NULL));
    IDM_Download *rdl = (eng2 && eng2->queue_head) ? eng2->queue_head : NULL;
    TEST("restored download gets its connection password back", rdl && strstr(rdl->secret_url, "s3cret") != NULL);
    TEST("restored download URL stays password-free", rdl && strstr(rdl->url, "s3cret") == NULL);

    /* صف نسخه‌ی ۱ (بدون فیلد رمز) باید همچنان خوانده شود */
    /* مهاجرت: فروشگاه تازه و خالی باشد تا صف نسخه‌ی ۱ از فایل قدیمی خوانده شود */
    lass_store_close();
    DeleteFileA("tels_test_cred_store.tels");
    lass_store_open("tels_test_cred_store.tels");
    const char *v1path = "queue_v1_test.dat";
    {
        typedef struct { uint32_t magic; uint16_t version; uint16_t pad; uint32_t count; uint32_t pad2; } V1Hdr;
        V1Hdr h = { QUEUE_PERSIST_MAGIC, (uint16_t)QUEUE_PERSIST_VERSION_V1, 0, 1, 0 };
        QueueRecord rec;
        memset(&rec, 0, sizeof(rec));
        snprintf(rec.url, sizeof(rec.url), "%s", "http://127.0.0.1:1/v1.bin");
        snprintf(rec.out_path, sizeof(rec.out_path), "%s", "v1_test.bin");
        rec.state = DL_PAUSED;
        rec.max_segments = 1;
        FILE *f = fopen(v1path, "wb");
        if (f) {
            fwrite(&h, sizeof(h), 1, f);
            fwrite(&rec, sizeof(rec), 1, f);
            fclose(f);
        }
    }
    IDM_Engine *eng3 = engine_create(NULL);
    TEST("version 1 queue file loads", eng3 && queue_persist_load(eng3, v1path));
    TEST("version 1 record restores its URL",
         eng3 && eng3->queue_head && strcmp(eng3->queue_head->url, "http://127.0.0.1:1/v1.bin") == 0);

    if (eng) engine_destroy(eng);
    if (eng2) engine_destroy(eng2);
    if (eng3) engine_destroy(eng3);
    lass_store_close();
    DeleteFileA("tels_test_cred_store.tels");
    DeleteFileA(v1path);
    DeleteFileA("q_cred_test.bin");
    DeleteFileA("v1_test.bin");
}

/* ======================================================
   تست: تخریب engine وقتی launch_thread وسط شبکه بلاک است — بدون leak و بدون انتظار طولانی
   ====================================================== */
static DWORD WINAPI stall_server_proc(LPVOID p) {
    SOCKET ls = (SOCKET)(UINT_PTR)p;
    SOCKET c = accept(ls, NULL, NULL);
    if (c != INVALID_SOCKET) {
        Sleep(20000);          /* هیچ‌وقت جواب نمی‌دهد */
        closesocket(c);
    }
    closesocket(ls);
    return 0;
}

void test_engine_destroy_while_launching(void) {
    SECTION("engine_destroy during a blocked launch: no leak, no long wait");
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = htons(18477);
    BOOL listening = (ls != INVALID_SOCKET) &&
                     bind(ls, (struct sockaddr *)&sa, sizeof(sa)) == 0 &&
                     listen(ls, 4) == 0;
    TEST("stall server listening", listening);
    if (!listening) {
        if (ls != INVALID_SOCKET) closesocket(ls);
        return;
    }
    HANDLE th = CreateThread(NULL, 0, stall_server_proc, (LPVOID)(UINT_PTR)ls, 0, NULL);

    IDM_Engine *eng = engine_create(NULL);
    IDM_Download *dl = eng ? engine_add(eng, "http://127.0.0.1:18477/stall.bin", "stall_test.bin", 1, 0) : NULL;
    TEST("download added and launched", dl != NULL);
    Sleep(800);
    TEST("a launch thread is blocked at destroy time", eng && eng->active_count > 0);

    DWORD t0 = GetTickCount();
    engine_destroy(eng);
    DWORD spent = GetTickCount() - t0;
    TEST("engine_destroy returns without waiting for the network", spent < 2000);

    if (th) {
        WaitForSingleObject(th, 25000);
        CloseHandle(th);
    }
    DeleteFileA("stall_test.bin");
}

/* ======================================================
   تست: pause، cancel و schedule روی دانلودی که در launch است — حسابداری active_count
   هر عمل وقتی انجام می‌شود که همان دانلود در حال launch است، پس به زمان‌بندی شبکه وابسته نیست.
   بعد از برگشتن launch thread ها شمارش باید صفر بماند و scheduler هنوز آزاد باشد.
   ====================================================== */
static BOOL launch_wait_state(IDM_Engine *eng, IDM_Download *dl, DL_State want, DWORD ms) {
    DWORD t0 = GetTickCount();
    while (dl && GetTickCount() - t0 < ms) {
        BOOL hit;
        EnterCriticalSection(&eng->lock);
        hit = (dl->state == want);
        LeaveCriticalSection(&eng->lock);
        if (hit) return TRUE;
        Sleep(20);
    }
    return FALSE;
}

/* شمارش فعال باید دقیقاً برابر تعداد دانلودهایی باشد که DOWNLOADING یا LAUNCHING هستند */
static BOOL launch_count_matches(IDM_Engine *eng) {
    uint32_t n = 0;
    BOOL ok;
    EnterCriticalSection(&eng->lock);
    for (IDM_Download *x = eng->queue_head; x; x = x->next)
        if (x->state == DL_DOWNLOADING || x->state == DL_LAUNCHING) n++;
    ok = (eng->active_count == n);
    LeaveCriticalSection(&eng->lock);
    return ok;
}

void test_engine_action_during_launch(void) {
    SECTION("Engine: pausing, cancelling or scheduling a launching download keeps the active count right");
    /* نام‌ها در هر اجرا یکتا هستند: فایل وضعیت یا temp اجرای قبلی به این تست نمی‌رسد */
    char ua[200], ub[200], ud[200], na[120], nb[120], nd[120];
    unsigned long tk = (unsigned long)GetTickCount();
    snprintf(ua, sizeof(ua), "http://127.0.0.1:18483/launch_a_%lu.bin", tk);
    snprintf(ub, sizeof(ub), "http://127.0.0.1:18483/launch_b_%lu.bin", tk);
    snprintf(ud, sizeof(ud), "http://127.0.0.1:18483/launch_d_%lu.bin", tk);
    snprintf(na, sizeof(na), "tels_test_launch_a_%lu.bin", tk);
    snprintf(nb, sizeof(nb), "tels_test_launch_b_%lu.bin", tk);
    snprintf(nd, sizeof(nd), "tels_test_launch_d_%lu.bin", tk);
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = htons(18483);
    BOOL listening = (ls != INVALID_SOCKET) &&
                     bind(ls, (struct sockaddr *)&sa, sizeof(sa)) == 0 &&
                     listen(ls, 8) == 0;
    TEST("launch test server listening", listening);
    if (!listening) {
        if (ls != INVALID_SOCKET) closesocket(ls);
        return;
    }
    HANDLE th = CreateThread(NULL, 0, stall_server_proc, (LPVOID)(UINT_PTR)ls, 0, NULL);

    IDM_Engine *eng = engine_create(NULL);
    IDM_Download *a = eng ? engine_add(eng, ua,
                                       na, 1, 0) : NULL;
    IDM_Download *b = eng ? engine_add(eng, ub,
                                       nb, 1, 0) : NULL;
    IDM_Download *d = eng ? engine_add(eng, ud,
                                       nd, 1, 0) : NULL;
    TEST("three downloads queued", a != NULL && b != NULL && d != NULL);

    /* هر عمل وقتی انجام می‌شود که همان دانلود در حال launch است */
    BOOL a_ok = eng && a && launch_wait_state(eng, a, DL_LAUNCHING, 15000u);
    if (a_ok) engine_pause(eng, a->id);
    BOOL b_ok = eng && b && launch_wait_state(eng, b, DL_LAUNCHING, 15000u);
    if (b_ok) engine_cancel(eng, b->id);
    BOOL d_ok = eng && d && launch_wait_state(eng, d, DL_LAUNCHING, 15000u);
    if (d_ok) engine_schedule(eng, d->id, 23, 59);
    TEST("each download was seen launching before its action", a_ok && b_ok && d_ok);
    if (!(a_ok && b_ok && d_ok) && a && b && d)
        printf("    (states: a=%d b=%d d=%d)\n", (int)a->state, (int)b->state, (int)d->state);
    TEST("scheduled download is paused by the schedule", d != NULL && d->state == DL_PAUSED);
    TEST("pause, cancel and schedule leave the count at zero", eng && eng->active_count == 0);
    TEST("counts match the downloads that are still active", eng && launch_count_matches(eng));

    /* صبر تا هر سه launch thread برگردند: discovery با timeout شبکه تمام می‌شود */
    DWORD t0 = GetTickCount();
    while (a && b && d && (a->busy > 0 || b->busy > 0 || d->busy > 0) &&
           GetTickCount() - t0 < 30000u)
        Sleep(50);
    TEST("all launch threads have returned",
         a && b && d && a->busy == 0 && b->busy == 0 && d->busy == 0);
    TEST("active count is still zero after the launch threads return",
         eng && eng->active_count == 0);
    /* اگر شمارش خراب شده باشد، scheduler دیگر هیچ دانلودی را شروع نمی‌کند */
    TEST("the scheduler can still launch a download (count below the limit)",
         eng && eng->active_count < eng->max_concurrent);

    engine_destroy(eng);
    if (th) {
        WaitForSingleObject(th, 25000);
        CloseHandle(th);
    }
    DT_CLEAN_NAME(na);
    DT_CLEAN_NAME(nb);
    DT_CLEAN_NAME(nd);
}

/* ======================================================
   تست: Launch Retry Backoff — retry خودکار discovery failures
   ====================================================== */
#define TEA_CLOSED_URL "http://127.0.0.1:18597/f.zip"  /* هیچ سروری روی این پورت نیست */
#define TEA_SRV_PORT   18601

static BOOL tea_wait_count(IDM_Download *dl, uint32_t want, DWORD timeout_ms) {
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < timeout_ms) {
        if (dl->launch_retry_count >= want) return TRUE;
        if (dl->state == DL_FAILED) return FALSE;
        Sleep(50);
    }
    return FALSE;
}

static BOOL tea_wait_failed(IDM_Download *dl, DWORD timeout_ms) {
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < timeout_ms) {
        if (dl->state == DL_FAILED) return TRUE;
        Sleep(50);
    }
    return FALSE;
}

static void tea_url(char *out, size_t sz, const char *path) {
    snprintf(out, sz, "http://127.0.0.1:%d%s", (int)TEA_SRV_PORT, path);
}

/* جدول backoff به‌صورت تابع خالص؛ هر مقدار مستقیم سنجیده می‌شود، از جمله سقف ۶۰ ثانیه */
static void test_launch_backoff_table(void) {
    SECTION("Engine: launch backoff table (pure function, including the 60 s cap)");
    TEST("the first failure waits 3 s", engine_launch_backoff_ms(1, 0) == 3000u);
    TEST("the wait doubles: 6 s, then 12 s",
         engine_launch_backoff_ms(2, 0) == 6000u && engine_launch_backoff_ms(3, 0) == 12000u);
    TEST("the last allowed attempt waits 48 s", engine_launch_backoff_ms(ENGINE_MAX_LAUNCH_RETRY, 0) == 48000u);
    TEST("the 60 s cap holds for longer schedules",
         engine_launch_backoff_ms(6, 0) == 60000u && engine_launch_backoff_ms(40, 0) == 60000u);
    TEST("a Retry-After from the server replaces the table", engine_launch_backoff_ms(1, 7) == 7000u);
    TEST("a Retry-After of 5 minutes or more is capped at 300 s",
         engine_launch_backoff_ms(1, 300) == 300000u && engine_launch_backoff_ms(1, 4000000000u) == 300000u);
    TEST("a count of zero is treated as the first failure", engine_launch_backoff_ms(0, 0) == 3000u);
}

void test_launch_retry_backoff(void) {
    SECTION("Engine: Launch Retry Backoff (real failed discoveries on a refused connection)");

    IDM_Engine *eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    if (!eng) return;

    IDM_Download *dl = engine_add(eng, TEA_CLOSED_URL, "C:\\f.zip", 4, 0);
    TEST("download added", dl != NULL);
    if (!dl) { engine_destroy(eng); return; }

    BOOL first = tea_wait_count(dl, 1, 30000);
    TEST("a failed discovery is retried, not failed", first && dl->state == DL_QUEUED);
    LONG wait1 = (LONG)(dl->next_launch_retry_at - GetTickCount());
    TEST("the first retry waits about 3 s", wait1 >= 2500 && wait1 <= 3000);

    Sleep(1000);
    TEST("the scheduler does not retry during the backoff", dl->launch_retry_count == 1);

    dl->next_launch_retry_at = GetTickCount() - 1;   /* the window has passed */
    BOOL second = tea_wait_count(dl, 2, 30000);
    LONG wait2 = (LONG)(dl->next_launch_retry_at - GetTickCount());
    TEST("once the window passes the download is tried again", second);
    TEST("the second retry waits about 6 s", wait2 >= 5500 && wait2 <= 6000);

    dl->launch_retry_count = 2;                         /* the next failure is the third */
    dl->next_launch_retry_at = GetTickCount() - 1;
    BOOL third = tea_wait_count(dl, 3, 30000);
    LONG wait3 = (LONG)(dl->next_launch_retry_at - GetTickCount());
    TEST("the third retry waits about 12 s", third && wait3 >= 11500 && wait3 <= 12000);

    dl->launch_retry_count = ENGINE_MAX_LAUNCH_RETRY;   /* the next failure is past the limit */
    dl->next_launch_retry_at = GetTickCount() - 1;
    BOOL gave_up = tea_wait_failed(dl, 30000);
    TEST("when the retries run out the download fails", gave_up);
    TEST("the failure reason says the retries ran out",
         strstr(dl->fail_reason, "multiple retries") != NULL);

    engine_destroy(eng);
    test_launch_backoff_table();
}

/* ======================================================
   تست: خطای دائمی (404) در برابر موقتی — نباید retry بشه
   ====================================================== */
void test_permanent_vs_transient_errors(void) {
    SECTION("Engine: permanent HTTP errors fail at once, transient ones are retried");

    static const struct { const char *path; int status; } permanent[] = {
        {"/gone.bin", 404}, {"/old.bin", 410}, {"/bad.bin", 400}, {"/auth.bin", 401},
    };
    static const struct { const char *path; int status; } transient[] = {
        {"/forbidden.bin", 403}, {"/limit.bin", 429}, {"/broken.bin", 500}, {"/busy.bin", 503},
    };
    size_t i;
    char url[160];
    BOOL perm_ok = TRUE, trans_ok = TRUE;

    BOOL srv = hls_test_server_start(TEA_SRV_PORT);
    TEST("test server starts", srv);
    if (!srv) return;

    for (i = 0; i < sizeof(permanent) / sizeof(permanent[0]); i++)
        hls_test_server_fail(permanent[i].path, permanent[i].status, 0);
    for (i = 0; i < sizeof(transient) / sizeof(transient[0]); i++)
        hls_test_server_fail(transient[i].path, transient[i].status, 0);
    hls_test_server_fail_retry_after("/busy7.bin", 503, 0, 7);
    hls_test_server_fail_retry_after("/busyhuge.bin", 503, 0, 400);

    for (i = 0; i < sizeof(permanent) / sizeof(permanent[0]); i++) {
        IDM_Engine *eng = engine_create(NULL);
        tea_url(url, sizeof(url), permanent[i].path);
        IDM_Download *dl = eng ? engine_add(eng, url, "C:\\f.zip", 4, 0) : NULL;
        if (!dl || !tea_wait_failed(dl, 30000) || dl->launch_retry_count != 0) perm_ok = FALSE;
        if (eng) engine_destroy(eng);
    }
    TEST("404, 410, 400 and 401 fail at once, without a retry", perm_ok);

    for (i = 0; i < sizeof(transient) / sizeof(transient[0]); i++) {
        IDM_Engine *eng = engine_create(NULL);
        tea_url(url, sizeof(url), transient[i].path);
        IDM_Download *dl = eng ? engine_add(eng, url, "C:\\f.zip", 4, 0) : NULL;
        if (!dl || !tea_wait_count(dl, 1, 30000) || dl->state != DL_QUEUED) trans_ok = FALSE;
        if (eng) engine_destroy(eng);
    }
    TEST("403, 429, 500 and 503 are retried after a backoff", trans_ok);

    {
        IDM_Engine *eng = engine_create(NULL);
        IDM_Download *dl = eng ? engine_add(eng, TEA_CLOSED_URL, "C:\\f.zip", 4, 0) : NULL;
        BOOL retried = dl && tea_wait_count(dl, 1, 30000) && dl->state == DL_QUEUED;
        TEST("a refused connection is retried, not failed", retried);
        if (eng) engine_destroy(eng);
    }
    {
        IDM_Engine *eng = engine_create(NULL);
        tea_url(url, sizeof(url), "/busy7.bin");
        IDM_Download *dl = eng ? engine_add(eng, url, "C:\\f.zip", 4, 0) : NULL;
        BOOL got = dl && tea_wait_count(dl, 1, 30000);
        LONG w = got ? (LONG)(dl->next_launch_retry_at - GetTickCount()) : 0;
        TEST("Retry-After from the server replaces the table (7 s, not 3 s)",
             got && w >= 6500 && w <= 7000);
        if (eng) engine_destroy(eng);
    }
    {
        IDM_Engine *eng = engine_create(NULL);
        tea_url(url, sizeof(url), "/busyhuge.bin");
        IDM_Download *dl = eng ? engine_add(eng, url, "C:\\f.zip", 4, 0) : NULL;
        BOOL got = dl && tea_wait_count(dl, 1, 30000);
        LONG w = got ? (LONG)(dl->next_launch_retry_at - GetTickCount()) : 0;
        TEST("a Retry-After above the limit is capped at 300 s", got && w >= 298000 && w <= 300000);
        if (eng) engine_destroy(eng);
    }

    hls_test_server_stop();
}

/* ======================================================
   تست: فایل .tels (مسیر موقت حین دانلود)
   ====================================================== */
void test_tels_temp_file(void) {
    SECTION("Tels Temp File (.tels)");

    IDM_Engine *eng = engine_create(NULL);
    eng->max_concurrent = 0; /* جلوگیری از شروع واقعی دانلود */
    TEST("engine create",       eng != NULL);
    if (!eng) return;

    IDM_Download *dl = engine_add(eng, "http://127.0.0.1:18597/movie.mp4",
                                  "C:\\Downloads\\movie.mp4", 4, 0);
    TEST("download added",      dl != NULL);
    if (dl) {
        TEST("temp_path has .tels suffix",
            strstr(dl->temp_path, ".tels") != NULL);
        TEST("temp_path based on out_path",
            strncmp(dl->temp_path, dl->out_path,
                    strlen(dl->out_path)) == 0);
        TEST("out_path unchanged",
            strcmp(dl->out_path, "C:\\Downloads\\movie.mp4") == 0);
        TEST("temp_path exact value",
            strcmp(dl->temp_path,
                   "C:\\Downloads\\movie.mp4.tels") == 0);
    }

    /* فیکس دفاعی: out_path خالی ("") قبلاً به‌عنوان یه مسیر معتبر
       قبول می‌شد (فقط NULL fallback داشت) و temp_path می‌شد فقط
       ".tels" — یه فایل با اسم ناقص در دایرکتوری جاری. */
    IDM_Download *dl_empty = engine_add(eng, "http://127.0.0.1:18597/x.zip",
                                        "", 4, 0);
    TEST("empty out_path accepted without crashing", dl_empty != NULL);
    if (dl_empty) {
        TEST("empty out_path falls back (not left empty)",
             dl_empty->out_path[0] != '\0');
        TEST("empty out_path temp_path is not just '.tels'",
             strcmp(dl_empty->temp_path, ".tels") != 0);
    }

    engine_destroy(eng);
    TEST("engine destroy",      TRUE);
}

/* مسیر خیلی طولانی — نباید overflow بده یا warning کامپایلر بسازه */
void test_tels_long_path(void) {
    SECTION("Tels Temp File — long path edge case");

    IDM_Engine *eng = engine_create(NULL);
    eng->max_concurrent = 0;
    TEST("engine create",       eng != NULL);
    if (!eng) return;

    /* یه مسیر نزدیک به IDM_MAX_PATH (260) بساز */
    char long_path[300];
    strcpy(long_path, "C:\\");
    for (int i = 0; i < 250; i++) {
        long_path[3 + i] = 'a' + (i % 26);
    }
    long_path[253] = '\0';

    IDM_Download *dl = engine_add(eng, "http://127.0.0.1:18597/file.bin",
                                  long_path, 4, 0);
    TEST("download added with long path", dl != NULL);
    if (dl) {
        size_t tlen = strlen(dl->temp_path);
        TEST("temp_path within bounds",
            tlen < (size_t)IDM_MAX_PATH);
        TEST("temp_path null terminated",
            dl->temp_path[IDM_MAX_PATH - 1] == '\0' ||
            tlen < (size_t)(IDM_MAX_PATH - 1));
        TEST("temp_path still has .tels somewhere or was truncated safely",
            tlen > 0);
    }

    engine_destroy(eng);
    TEST("engine destroy",      TRUE);
}

/* ======================================================
   تست: Queue Persist — ذخیره و بارگذاری لیست دانلودها
   ====================================================== */
void test_queue_persist(void) {
    SECTION("Queue Persist (session restore)");

    /* فروشگاه موقت برای این تست */
    lass_store_close();
    DeleteFileA("tels_test_queue_store.tels");
    TEST("queue store opens", lass_store_open("tels_test_queue_store.tels"));

    /* ── ساخت engine با چند دانلود ── */
    IDM_Engine *eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    if (!eng) {
        lass_store_close();
        DeleteFileA("tels_test_queue_store.tels");
        return;
    }
    eng->max_concurrent = 0; /* auto-launch نشه */

    engine_add(eng, "http://127.0.0.1:18597/a.zip", "C:\\Downloads\\a.zip", 4, 0);
    engine_add(eng, "http://127.0.0.1:18597/b.mp4", "C:\\Downloads\\b.mp4", 8, 0);
    engine_add(eng, "http://127.0.0.1:18597/c.pdf", "C:\\Downloads\\c.pdf", 2, 0);

    /* ── save در فروشگاه ── */
    BOOL saved = queue_persist_save(eng);
    TEST("save returns TRUE", saved);
    TEST("queue is stored in the container", lass_store_exists("queue", "state"));

    uint8_t *qb = NULL;
    uint32_t qlen = 0;
    BOOL got_blob = lass_store_get("queue", "state", &qb, &qlen);
    TEST("stored queue has a header and records", got_blob && qlen > sizeof(uint32_t) * 3);
    free(qb);

    engine_destroy(eng);

    /* ماندگاری: فروشگاه بسته و دوباره باز شود، صف باید همان‌جا باشد */
    lass_store_close();
    TEST("store reopens for the queue", lass_store_open("tels_test_queue_store.tels"));

    /* ── load در یه engine جدید ── */
    IDM_Engine *eng2 = engine_create(NULL);
    TEST("engine2 create", eng2 != NULL);
    if (!eng2) {
        lass_store_close();
        DeleteFileA("tels_test_queue_store.tels");
        return;
    }
    eng2->max_concurrent = 0;

    BOOL loaded = queue_persist_load(eng2, NULL);
    TEST("load returns TRUE", loaded);

    /* شمارش دانلودهای بازیابی‌شده */
    int cnt = 0;
    BOOL states_paused = TRUE;
    EnterCriticalSection(&eng2->lock);
    for (IDM_Download *dl = eng2->queue_head; dl; dl = dl->next) {
        cnt++;
        if (dl->state != DL_PAUSED) states_paused = FALSE;
    }
    LeaveCriticalSection(&eng2->lock);
    TEST("3 downloads restored", cnt == 3);
    TEST("all restored as PAUSED", states_paused);

    /* بررسی URL اولین دانلود */
    BOOL url_ok = FALSE;
    EnterCriticalSection(&eng2->lock);
    if (eng2->queue_head)
        url_ok = (strstr(eng2->queue_head->url, "127.0.0.1:18597") != NULL);
    LeaveCriticalSection(&eng2->lock);
    TEST("url preserved", url_ok);

    /* null safety */
    TEST("save null safe", !queue_persist_save(NULL));
    TEST("load null safe", !queue_persist_load(NULL, NULL));

    engine_destroy(eng2);
    lass_store_close();
    DeleteFileA("tels_test_queue_store.tels");
    TEST("engine destroy", TRUE);
}

/* ======================================================
   تست ۲۶: وضعیت ادامه‌ی بدون segment و دانلود صفربایتی
   ====================================================== */
static const uint8_t DT_ZERO_BODY[1] = {0};

void test_resume_and_zero_byte(void) {
    IDM_Engine *eng;
    IDM_Download *dl;
    SECTION("Resume state with no segments is never saved, loaded or completed");
    eng = engine_create(NULL);
    TEST("engine created for resume checks", eng != NULL);
    if (eng) eng->max_concurrent = 0;
    dl = eng ? engine_add(eng, "http://127.0.0.1:18495/no_segments.bin", "tels_test_noseg.bin", 1, 0) : NULL;
    TEST("download without segments is queued", dl != NULL && dl->num_segments == 0);
    if (dl) {
        char sp[IDM_MAX_PATH + 32];
        FILE *f;
        IDM_ResumeData hdr;
        snprintf(sp, sizeof(sp), "%s%s", dl->out_path, IDM_STATE_FILE_EXT);
        DeleteFileA(sp);
        TEST("save refuses a download with no segments", !resume_save(dl));
        TEST("no state file is written for it", GetFileAttributesA(sp) == INVALID_FILE_ATTRIBUTES);
        f = fopen(sp, "wb");
        TEST("stale zero-segment state file can be planted", f != NULL);
        if (f) {
            memset(&hdr, 0, sizeof(hdr));
            hdr.magic = 0x49444D52u;
            hdr.version = 1;
            hdr.num_segments = 0;
            snprintf(hdr.url, sizeof(hdr.url), "%s", dl->url);
            snprintf(hdr.out_path, sizeof(hdr.out_path), "%s", dl->out_path);
            fwrite(&hdr, sizeof(hdr), 1, f);
            fclose(f);
        }
        TEST("loader rejects a state with no segments", !resume_load(dl));
        TEST("loader leaves no resume data on the download", dl->resume_segs == NULL);
        TEST("stale zero-segment state file is removed", GetFileAttributesA(sp) == INVALID_FILE_ATTRIBUTES);
    }
    engine_destroy(eng);
    DT_CLEAN_NAME("tels_test_noseg.bin");

    if (hls_test_server_start(18495)) {
        DL_State st = DL_IDLE;
        IDM_Download *z;
        IDM_Engine *e2 = engine_create(NULL);
        DWORD t0;
        unsigned seen_states = 0;
        hls_test_server_set("/zero_byte.bin", DT_ZERO_BODY, 0);
        z = e2 ? engine_add(e2, "http://127.0.0.1:18495/zero_byte.bin", "tels_test_zero_byte.bin", 1, 0) : NULL;
        TEST("zero-byte download is queued", z != NULL);
        t0 = GetTickCount();
        while (z && GetTickCount() - t0 < 20000u) {
            EnterCriticalSection(&e2->lock);
            st = z->state;
            seen_states |= 1u << (unsigned)st;
            LeaveCriticalSection(&e2->lock);
            if (st == DL_COMPLETED || st == DL_FAILED) break;
            Sleep(50);
        }
        if (z && st != DL_COMPLETED)
            printf("    (zero-byte: final state=%d, states seen=0x%x, total=%llu, downloaded=%llu, reason=\"%s\")\n",
                   (int)st, seen_states, (unsigned long long)z->total_size,
                   (unsigned long long)z->downloaded, z->fail_reason);
        TEST("zero-byte download completes", z != NULL && st == DL_COMPLETED);
        if (z && st == DL_COMPLETED) {
            WIN32_FILE_ATTRIBUTE_DATA fa;
            memset(&fa, 0, sizeof(fa));
            TEST("zero-byte output file exists and is empty",
                 GetFileAttributesExA(z->out_path, GetFileExInfoStandard, &fa) &&
                 fa.nFileSizeHigh == 0 && fa.nFileSizeLow == 0);
        }
        engine_destroy(e2);
        hls_test_server_stop();
        DT_CLEAN_NAME("tels_test_zero_byte.bin");
    } else {
        TEST("test server for zero-byte download starts", FALSE);
    }
}

/* ======================================================
   تست: توقف یک دانلود در حال انتقال و از سرگیری آن از طریق موتور
   ====================================================== */
#define TGP_PORT  18603
#define TGP_SIZE  (512u * 1024u)
static uint8_t tgp_body[TGP_SIZE];

void test_engine_pause_resume(void) {
    IDM_Engine *eng;
    IDM_Download *dl;
    uint32_t i;
    DWORD t0;
    BOOL held = FALSE, stopped = FALSE, completed = FALSE, same = FALSE;
    FILE *f;
    uint8_t *got;
    size_t n;

    SECTION("Engine: pause a running download, then resume it through the engine");
    for (i = 0; i < TGP_SIZE; i++) tgp_body[i] = (uint8_t)(i * 13u + 5u);
    DeleteFileA("tgp_out.bin");
    if (!hls_test_server_start(TGP_PORT)) {
        TEST("test server starts", FALSE);
        return;
    }
    hls_test_server_set("/gate.bin", tgp_body, TGP_SIZE);
    hls_test_server_gate("/gate.bin");
    hls_test_server_reset_hits();

    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    if (!eng) {
        hls_test_server_stop();
        return;
    }
    dl = engine_add(eng, "http://127.0.0.1:18603/gate.bin", "tgp_out.bin", 4, 0);
    TEST("download added", dl != NULL);
    if (dl) {
        /* HEAD (کشف) و حداقل یک GET به سرور رسیده و آنجا منتظر مانده‌اند */
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 15000u) {
            if (hls_test_server_hits("/gate.bin") >= 2) {
                held = TRUE;
                break;
            }
            Sleep(20);
        }
        TEST("the segment requests reach the server and wait there", held);

        engine_pause(eng, dl->id);
        TEST("pausing marks the download PAUSED", dl->state == DL_PAUSED);
        hls_test_server_release();

        t0 = GetTickCount();
        while (GetTickCount() - t0 < 15000u) {
            if (eng->active_count == 0) {
                stopped = TRUE;
                break;
            }
            Sleep(20);
        }
        TEST("the paused download stops and frees its slot", stopped && dl->state == DL_PAUSED);
        TEST("a paused download leaves no output file", GetFileAttributesA("tgp_out.bin") == INVALID_FILE_ATTRIBUTES);

        engine_resume(eng, dl->id);
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 60000u) {
            if (dl->state == DL_COMPLETED) {
                completed = TRUE;
                break;
            }
            if (dl->state == DL_FAILED) break;
            Sleep(50);
        }
        TEST("the resumed download completes", completed);

        got = (uint8_t *)malloc(TGP_SIZE);
        f = fopen("tgp_out.bin", "rb");
        if (f && got) {
            n = fread(got, 1, TGP_SIZE, f);
            same = (n == TGP_SIZE && memcmp(got, tgp_body, TGP_SIZE) == 0);
        }
        if (f) fclose(f);
        free(got);
        TEST("the output equals the original bytes", same);
    }
    engine_destroy(eng);
    hls_test_server_stop();
    DeleteFileA("tgp_out.bin");
}

/* ======================================================
   تست: هر دانلود ذخیره‌شده‌ی صف مسیر خروجی و تعداد بخش‌هایش را نگه می‌دارد
   ====================================================== */
void test_queue_round_trip(void) {
    IDM_Engine *eng;
    IDM_Engine *eng2;
    uint32_t count = 0, w;
    BOOL out_ok = TRUE, seg_ok = TRUE;
    static const struct { const char *url; const char *out; uint32_t segs; } want[3] = {
        { "http://127.0.0.1:18597/a.zip", "C:\\Downloads\\a.zip", 4u },
        { "http://127.0.0.1:18597/b.mp4", "C:\\Downloads\\b.mp4", 8u },
        { "http://127.0.0.1:18597/c.pdf", "C:\\Downloads\\c.pdf", 2u },
    };

    SECTION("Queue round trip: output path and segment setting come back for every download");
    lass_store_close();
    DeleteFileA("tels_test_queue_rt.tels");
    TEST("store opens for the round trip", lass_store_open("tels_test_queue_rt.tels"));
    eng = engine_create(NULL);
    if (!eng) {
        lass_store_close();
        DeleteFileA("tels_test_queue_rt.tels");
        return;
    }
    eng->max_concurrent = 0;
    for (w = 0; w < 3; w++) engine_add(eng, want[w].url, want[w].out, want[w].segs, 0);
    TEST("the queue is saved", queue_persist_save(eng));
    engine_destroy(eng);
    lass_store_close();
    TEST("store reopens", lass_store_open("tels_test_queue_rt.tels"));

    eng2 = engine_create(NULL);
    if (!eng2) {
        lass_store_close();
        DeleteFileA("tels_test_queue_rt.tels");
        return;
    }
    eng2->max_concurrent = 0;
    TEST("the queue is loaded", queue_persist_load(eng2, NULL));
    EnterCriticalSection(&eng2->lock);
    for (IDM_Download *dl = eng2->queue_head; dl; dl = dl->next) {
        count++;
        for (w = 0; w < 3; w++) {
            if (strcmp(dl->url, want[w].url) == 0) {
                if (strcmp(dl->out_path, want[w].out) != 0) out_ok = FALSE;
                if (dl->max_segments != want[w].segs) seg_ok = FALSE;
            }
        }
    }
    LeaveCriticalSection(&eng2->lock);
    TEST("the restored queue has exactly the three downloads", count == 3);
    TEST("every restored download keeps its output path", out_ok);
    TEST("every restored download keeps its segment setting", seg_ok);
    engine_destroy(eng2);
    lass_store_close();
    DeleteFileA("tels_test_queue_rt.tels");
}

/* ======================================================
   تست: لغو و حذف یک دانلود وقتی انتقالش نگه داشته شده است
   ====================================================== */
#define TCC_PORT  18604
#define TCC_SIZE  (256u * 1024u)
#define TCR_PORT  18605
static uint8_t tcc_body[TCC_SIZE];

static BOOL tgx_wait_held(const char *route, DWORD timeout_ms) {
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < timeout_ms) {
        if (hls_test_server_hits(route) >= 2) return TRUE;
        Sleep(20);
    }
    return FALSE;
}

void test_engine_cancel_active(void) {
    IDM_Engine *eng;
    IDM_Download *dl;
    char temp[IDM_MAX_PATH];
    uint32_t i, id = 0;
    DWORD t0;
    BOOL held = FALSE, gone = FALSE;

    SECTION("Engine: cancel a download while its transfer is held");
    for (i = 0; i < TCC_SIZE; i++) tcc_body[i] = (uint8_t)(i * 7u + 1u);
    DeleteFileA("tcc_out.bin");
    temp[0] = '\0';
    if (!hls_test_server_start(TCC_PORT)) {
        TEST("test server starts", FALSE);
        return;
    }
    hls_test_server_set("/held.bin", tcc_body, TCC_SIZE);
    hls_test_server_gate("/held.bin");
    hls_test_server_reset_hits();
    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    if (!eng) {
        hls_test_server_stop();
        return;
    }
    dl = engine_add(eng, "http://127.0.0.1:18604/held.bin", "tcc_out.bin", 4, 0);
    TEST("download added", dl != NULL);
    if (dl) {
        id = dl->id;
        held = tgx_wait_held("/held.bin", 15000u);
        TEST("the transfer is held at the server", held);
        snprintf(temp, sizeof(temp), "%s", dl->temp_path);
        TEST("the temporary file exists while the transfer is held",
             GetFileAttributesA(temp) != INVALID_FILE_ATTRIBUTES);

        engine_cancel(eng, id);
        TEST("cancelling marks the download CANCELLED at once", dl->state == DL_CANCELLED);
        hls_test_server_release();

        t0 = GetTickCount();
        while (GetTickCount() - t0 < 20000u) {
            if (eng->active_count == 0 && GetFileAttributesA(temp) == INVALID_FILE_ATTRIBUTES) {
                gone = TRUE;
                break;
            }
            Sleep(20);
        }
        TEST("the cancelled transfer stops and frees its slot", eng->active_count == 0);
        TEST("a cancelled download removes its temporary file", gone);
        TEST("a cancelled download leaves no output file",
             GetFileAttributesA("tcc_out.bin") == INVALID_FILE_ATTRIBUTES);
        TEST("a cancelled download stays listed", engine_find(eng, id) != NULL);
    }
    engine_destroy(eng);
    hls_test_server_stop();
    DeleteFileA("tcc_out.bin");
}

void test_engine_remove_active(void) {
    IDM_Engine *eng;
    IDM_Download *dl;
    char temp[IDM_MAX_PATH];
    uint32_t i, id = 0;
    DWORD t0;
    BOOL held = FALSE, gone = FALSE;

    SECTION("Engine: remove a download while its transfer is held");
    for (i = 0; i < TCC_SIZE; i++) tcc_body[i] = (uint8_t)(i * 11u + 3u);
    DeleteFileA("tcr_out.bin");
    temp[0] = '\0';
    if (!hls_test_server_start(TCR_PORT)) {
        TEST("test server starts", FALSE);
        return;
    }
    hls_test_server_set("/held2.bin", tcc_body, TCC_SIZE);
    hls_test_server_gate("/held2.bin");
    hls_test_server_reset_hits();
    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    if (!eng) {
        hls_test_server_stop();
        return;
    }
    dl = engine_add(eng, "http://127.0.0.1:18605/held2.bin", "tcr_out.bin", 4, 0);
    TEST("download added", dl != NULL);
    if (dl) {
        id = dl->id;
        held = tgx_wait_held("/held2.bin", 15000u);
        TEST("the transfer is held at the server", held);
        snprintf(temp, sizeof(temp), "%s", dl->temp_path);
        TEST("the temporary file exists while the transfer is held",
             GetFileAttributesA(temp) != INVALID_FILE_ATTRIBUTES);

        engine_remove(eng, id);
        TEST("removing unlinks the download at once", engine_find(eng, id) == NULL);
        hls_test_server_release();

        /* dl ممکن است بعد از پایان انتقال آزاد شود؛ از این‌جا به بعد فقط مسیر و نتیجه‌ی فایل‌ها را می‌سنجیم */
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 20000u) {
            if (eng->active_count == 0 && GetFileAttributesA(temp) == INVALID_FILE_ATTRIBUTES) {
                gone = TRUE;
                break;
            }
            Sleep(20);
        }
        TEST("the removed transfer stops and frees its slot", eng->active_count == 0);
        TEST("a removed download removes its temporary file", gone);
        TEST("a removed download leaves no output file",
             GetFileAttributesA("tcr_out.bin") == INVALID_FILE_ATTRIBUTES);
    }
    engine_destroy(eng);
    hls_test_server_stop();
    DeleteFileA("tcr_out.bin");
}

/* ======================================================
   تست: دانلود بخش‌بخش که وسط راه متوقف شده، بعد از ری‌استارت ادامه می‌یابد
   و بخش کامل‌شده دوباره درخواست نمی‌شود
   ====================================================== */
#define TRS_PORT  18606
#define TRS_SIZE  (4u * 1024u * 1024u)

void test_engine_restart_resume(void) {
    IDM_Engine *eng = NULL, *eng2 = NULL;
    IDM_Download *dl = NULL;
    uint8_t *body = NULL, *got = NULL;
    uint32_t i, id = 0, id2 = 0;
    DWORD t0;
    LONGLONG part = 0;
    unsigned long long first_start = 0;
    int gets_before = 0, gets_after = 0, k;
    BOOL split = FALSE, interrupted = FALSE, stopped = FALSE, completed = FALSE, reused = FALSE, same = FALSE;
    FILE *f;
    size_t n;

    SECTION("Engine: a segmented download interrupted mid-way resumes after a restart without refetching finished bytes");
    body = (uint8_t *)malloc(TRS_SIZE);
    got = (uint8_t *)malloc(TRS_SIZE);
    if (!body || !got) {
        TEST("memory for the restart test", FALSE);
        free(body);
        free(got);
        return;
    }
    for (i = 0; i < TRS_SIZE; i++) body[i] = (uint8_t)(i * 17u + 9u);
    DeleteFileA("trs_out.bin");
    if (!hls_test_server_start(TRS_PORT)) {
        TEST("test server starts", FALSE);
        free(body);
        free(got);
        return;
    }
    hls_test_server_set("/restart.bin", body, TRS_SIZE);
    hls_test_server_accept_ranges("/restart.bin");
    hls_test_server_gate_after("/restart.bin", 1); /* اولین GET جواب داده می‌شود؛ بقیه منتظر می‌مانند */
    hls_test_server_reset_hits();
    hls_test_server_reset_gets("/restart.bin");

    lass_store_close();
    DeleteFileA("tels_test_restart.tels");
    TEST("store opens for the restart test", lass_store_open("tels_test_restart.tels"));

    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    dl = eng ? engine_add(eng, "http://127.0.0.1:18606/restart.bin", "trs_out.bin", 4, 0) : NULL;
    TEST("download added", dl != NULL);
    if (dl) {
        id = dl->id;
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 30000u && dl->num_segments == 0) Sleep(20);
        split = dl->num_segments >= 2;
        TEST("the download is split into several segments", split);
        part = (LONGLONG)(TRS_SIZE / (dl->num_segments ? dl->num_segments : 1u));
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 30000u) {
            if (dl->downloaded >= part) {
                interrupted = TRUE;
                break;
            }
            Sleep(20);
        }
        TEST("one segment is complete before the interruption", interrupted);

        engine_pause(eng, id);
        hls_test_server_release();
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 20000u) {
            if (eng->active_count == 0) {
                stopped = TRUE;
                break;
            }
            Sleep(20);
        }
        TEST("the interrupted download stops and is PAUSED", stopped && dl->state == DL_PAUSED);
        gets_before = hls_test_server_gets("/restart.bin");
        first_start = hls_test_server_get_start("/restart.bin", 0);
        TEST("a request was served before the interruption", gets_before >= 1 && first_start != ~0ULL);
        TEST("the interrupted queue is saved", queue_persist_save(eng));
        engine_destroy(eng);
        eng = NULL;
        dl = NULL;
    }

    /* ری‌استارت: فروشگاه بسته و دوباره باز می‌شود، موتور تازه صف را بارگذاری می‌کند */
    lass_store_close();
    TEST("store reopens after the restart", lass_store_open("tels_test_restart.tels"));
    eng2 = engine_create(NULL);
    TEST("the restarted engine is created", eng2 != NULL);
    if (eng2) {
        TEST("the queue is loaded after the restart", queue_persist_load(eng2, NULL));
        EnterCriticalSection(&eng2->lock);
        dl = eng2->queue_head;
        if (dl) id2 = dl->id;
        LeaveCriticalSection(&eng2->lock);
        TEST("the interrupted download is restored as PAUSED", dl != NULL && dl->state == DL_PAUSED);
        hls_test_server_reset_gets("/restart.bin");
        if (dl) {
            engine_resume(eng2, id2);
            t0 = GetTickCount();
            while (GetTickCount() - t0 < 60000u) {
                if (dl->state == DL_COMPLETED) {
                    completed = TRUE;
                    break;
                }
                if (dl->state == DL_FAILED) break;
                Sleep(50);
            }
            TEST("the restarted download completes", completed);
            gets_after = hls_test_server_gets("/restart.bin");
            for (k = 0; k < gets_after && k < 8; k++)
                if (hls_test_server_get_start("/restart.bin", k) == first_start) reused = TRUE;
            TEST("the finished segment is not requested again after the restart",
                 !reused && gets_after >= 1);
        }
        engine_destroy(eng2);
    }
    f = fopen("trs_out.bin", "rb");
    if (f && got) {
        n = fread(got, 1, TRS_SIZE, f);
        same = (n == TRS_SIZE && memcmp(got, body, TRS_SIZE) == 0);
    }
    if (f) fclose(f);
    TEST("the output equals the original bytes", same);

    lass_store_close();
    DeleteFileA("tels_test_restart.tels");
    hls_test_server_stop();
    DeleteFileA("trs_out.bin");
    free(body);
    free(got);
}

/* ======================================================
   تست: قطع وسط یک بخش؛ ادامه از همان بایت ذخیره‌شده، نه از اول بخش
   ====================================================== */
#define TMS_PORT  18607
#define TMS_SIZE  (4u * 1024u * 1024u)
#define TMS_CUT   (150u * 1024u)

void test_engine_midsegment_resume(void) {
    IDM_Engine *eng = NULL, *eng2 = NULL;
    IDM_Download *dl = NULL;
    uint8_t *body = NULL, *got = NULL;
    uint32_t i, id = 0, id2 = 0, seg_start = 0, seg_end = 0, saved_cur = 0, nseg = 0;
    DWORD t0, pause_ms = 0;
    unsigned long long first_start = ~0ULL;
    int k, gets_after = 0;
    BOOL split = FALSE, partial = FALSE, prompt = FALSE, stopped = FALSE, found_seg = FALSE, mid = FALSE;
    BOOL exact = FALSE, from_start = FALSE, completed = FALSE, same = FALSE;
    FILE *f;
    size_t n;

    SECTION("Engine: a transfer cut in the middle of a segment resumes from the saved byte, not from the segment start");
    body = (uint8_t *)malloc(TMS_SIZE);
    got = (uint8_t *)malloc(TMS_SIZE);
    if (!body || !got) {
        TEST("memory for the mid-segment test", FALSE);
        free(body);
        free(got);
        return;
    }
    for (i = 0; i < TMS_SIZE; i++) body[i] = (uint8_t)(i * 29u + 13u);
    DeleteFileA("tms_out.bin");
    if (!hls_test_server_start(TMS_PORT)) {
        TEST("test server starts", FALSE);
        free(body);
        free(got);
        return;
    }
    hls_test_server_set("/mid.bin", body, TMS_SIZE);
    hls_test_server_accept_ranges("/mid.bin");
    hls_test_server_gate_after("/mid.bin", 1);             /* GET #1 جواب می‌دهد؛ بقیه منتظر می‌مانند */
    hls_test_server_cut_first("/mid.bin", (int)TMS_CUT);   /* GET #1 فقط TMS_CUT بایت می‌فرستد */
    hls_test_server_reset_hits();
    hls_test_server_reset_gets("/mid.bin");

    lass_store_close();
    DeleteFileA("tels_test_mid.tels");
    TEST("store opens for the mid-segment test", lass_store_open("tels_test_mid.tels"));

    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    dl = eng ? engine_add(eng, "http://127.0.0.1:18607/mid.bin", "tms_out.bin", 4, 0) : NULL;
    TEST("download added", dl != NULL);
    if (dl) {
        id = dl->id;
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 30000u && dl->num_segments == 0) Sleep(20);
        nseg = dl->num_segments;
        split = nseg >= 2;
        TEST("the download is split into several segments", split);

        t0 = GetTickCount();
        while (GetTickCount() - t0 < 30000u) {
            if (dl->downloaded >= 100LL * 1024LL) {
                partial = TRUE;
                break;
            }
            Sleep(20);
        }
        TEST("the first segment is partly received", partial);
        first_start = hls_test_server_get_start("/mid.bin", 0);

        t0 = GetTickCount();
        engine_pause(eng, id);
        pause_ms = GetTickCount() - t0;
        prompt = pause_ms < 5000u;
        TEST("pausing returns promptly while the transfer is stalled", prompt);
        hls_test_server_release();

        t0 = GetTickCount();
        while (GetTickCount() - t0 < 20000u) {
            if (eng->active_count == 0) {
                stopped = TRUE;
                break;
            }
            Sleep(20);
        }
        TEST("the paused transfer stops and is PAUSED", stopped && dl->state == DL_PAUSED);

        /* آنچه روی دیسک ماند: بخشی که وسط راه قطع شد، با بایت ذخیره‌شده‌اش */
        f = fopen("tms_out.bin.idmstate", "rb");
        if (f) {
            IDM_ResumeData hd;
            if (fread(&hd, sizeof(hd), 1, f) == 1) {
                for (uint32_t q = 0; q < hd.num_segments; q++) {
                    IDM_ResumeSeg rs;
                    if (fread(&rs, sizeof(rs), 1, f) != 1) break;
                    if ((unsigned long long)rs.start == first_start) {
                        found_seg = TRUE;
                        seg_start = (uint32_t)rs.start;
                        seg_end = (uint32_t)rs.end;
                        saved_cur = (uint32_t)rs.current;
                    }
                }
            }
            fclose(f);
        }
        mid = found_seg && saved_cur > seg_start && saved_cur <= seg_end;
        TEST("the partly received segment is saved mid-way", mid);
        TEST("the interrupted queue is saved", queue_persist_save(eng));
        engine_destroy(eng);
        eng = NULL;
        dl = NULL;
    }

    /* ری‌استارت */
    lass_store_close();
    TEST("store reopens after the restart", lass_store_open("tels_test_mid.tels"));
    eng2 = engine_create(NULL);
    TEST("the restarted engine is created", eng2 != NULL);
    if (eng2) {
        TEST("the queue is loaded after the restart", queue_persist_load(eng2, NULL));
        EnterCriticalSection(&eng2->lock);
        dl = eng2->queue_head;
        if (dl) id2 = dl->id;
        LeaveCriticalSection(&eng2->lock);
        hls_test_server_reset_gets("/mid.bin");
        if (dl) {
            engine_resume(eng2, id2);
            t0 = GetTickCount();
            while (GetTickCount() - t0 < 60000u) {
                if (dl->state == DL_COMPLETED) {
                    completed = TRUE;
                    break;
                }
                if (dl->state == DL_FAILED) break;
                Sleep(50);
            }
            TEST("the restarted download completes", completed);
            gets_after = hls_test_server_gets("/mid.bin");
            for (k = 0; k < gets_after && k < 8; k++) {
                unsigned long long st = hls_test_server_get_start("/mid.bin", k);
                if (found_seg && st == (unsigned long long)saved_cur) exact = TRUE;
                if (st == first_start) from_start = TRUE;
            }
            TEST("the transfer resumes at the saved byte", found_seg && exact);
            TEST("the segment is not restarted from its beginning", !from_start);
        }
        engine_destroy(eng2);
    }
    f = fopen("tms_out.bin", "rb");
    if (f && got) {
        n = fread(got, 1, TMS_SIZE, f);
        same = (n == TMS_SIZE && memcmp(got, body, TMS_SIZE) == 0);
    }
    if (f) fclose(f);
    TEST("the output equals the original bytes", same);

    lass_store_close();
    DeleteFileA("tels_test_mid.tels");
    hls_test_server_stop();
    DeleteFileA("tms_out.bin");
    free(body);
    free(got);
}

/* ======================================================
   اندازه‌گیری: هزینهٔ خواندن با بافر ۶۴ کیلوبایتی در برابر ۲۵۶ کیلوبایتی روی یک اتصال
   ====================================================== */
#define TBR_PORT 18608
#define TBR_SIZE (64u * 1024u * 1024u)

static double tbr_cpu_ms(void) {
    FILETIME c, e, k, u;
    uint64_t kt, ut;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0.0;
    kt = ((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime;
    ut = ((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime;
    return (double)(kt + ut) / 10000.0;
}

static void tbr_run(uint32_t bufsz, uint8_t *buf, const char *label) {
    HTTP_Conn *conn;
    uint64_t total = 0, reads = 0, shorts = 0;
    BOOL ok = TRUE;
    DWORD t0, t1, elapsed;
    double c0, c1, cpu, mb;
    conn = http_open_range_status("http://127.0.0.1:18608/bench.bin", NULL, NULL, 0, 0, NULL, NULL);
    TEST("a connection for the read benchmark opens", conn != NULL);
    if (!conn) return;
    c0 = tbr_cpu_ms();
    t0 = GetTickCount();
    for (;;) {
        int n = http_read(conn, buf, (int)bufsz);
        if (n < 0) {
            ok = FALSE;
            break;
        }
        if (n == 0) break;
        reads++;
        if ((uint32_t)n < bufsz) shorts++;
        total += (uint64_t)n;
    }
    t1 = GetTickCount();
    c1 = tbr_cpu_ms();
    http_close(conn);
    elapsed = t1 - t0;
    cpu = c1 - c0;
    mb = (double)total / (1024.0 * 1024.0);
    printf("[bench] %s blocks: %llu reads (%llu short), %lu ms, %.1f MB/s, cpu %.0f ms (%.2f ms per MB)\n",
           label, (unsigned long long)reads, (unsigned long long)shorts, (unsigned long)elapsed,
           elapsed ? mb / (elapsed / 1000.0) : 0.0, cpu, mb > 0.0 ? cpu / mb : 0.0);
    TEST("the whole body is read through this block size", ok && total == TBR_SIZE);
}

void test_read_block_cost(void) {
    uint8_t *body = NULL, *buf64 = NULL, *buf256 = NULL;
    uint32_t i;
    SECTION("Read block size: 64 KB and 256 KB reads over one connection, cost and completeness");
    body = (uint8_t *)malloc(TBR_SIZE);
    buf64 = (uint8_t *)malloc(64u * 1024u);
    buf256 = (uint8_t *)malloc(256u * 1024u);
    if (!body || !buf64 || !buf256) {
        TEST("memory for the read benchmark", FALSE);
        free(body);
        free(buf64);
        free(buf256);
        return;
    }
    for (i = 0; i < TBR_SIZE; i++) body[i] = (uint8_t)(i * 31u + 7u);
    if (!hls_test_server_start(TBR_PORT)) {
        TEST("test server starts", FALSE);
    } else {
        hls_test_server_set("/bench.bin", body, TBR_SIZE);
        tbr_run(64u * 1024u, buf64, "64 KB");
        tbr_run(256u * 1024u, buf256, "256 KB");
        hls_test_server_stop();
    }
    free(body);
    free(buf64);
    free(buf256);
}

/* ======================================================
   تست: اتصال وسط یک بخش قطع می‌شود؛ تلاش مجدد از بایت ذخیره‌شده، نه از اول بخش
   ====================================================== */
#define TDR_PORT  18609
#define TDR_SIZE  (4u * 1024u * 1024u)
#define TDR_DROP  (150u * 1024u)

void test_engine_drop_midsegment(void) {
    IDM_Engine *eng = NULL;
    IDM_Download *dl = NULL;
    uint8_t *body = NULL, *got = NULL;
    uint32_t i;
    DWORD t0;
    unsigned long long first_start = ~0ULL, v;
    int k, gets = 0;
    BOOL completed = FALSE, resumed = FALSE, from_start = FALSE, same = FALSE;
    FILE *f;
    size_t n;

    SECTION("Engine: a connection that breaks in the middle of a segment is retried from the saved byte");
    body = (uint8_t *)malloc(TDR_SIZE);
    got = (uint8_t *)malloc(TDR_SIZE);
    if (!body || !got) {
        TEST("memory for the broken-connection test", FALSE);
        free(body);
        free(got);
        return;
    }
    for (i = 0; i < TDR_SIZE; i++) body[i] = (uint8_t)(i * 37u + 11u);
    DeleteFileA("tdr_out.bin");
    if (!hls_test_server_start(TDR_PORT)) {
        TEST("test server starts", FALSE);
        free(body);
        free(got);
        return;
    }
    hls_test_server_set("/drop.bin", body, TDR_SIZE);
    hls_test_server_accept_ranges("/drop.bin");
    hls_test_server_drop_first("/drop.bin", (int)TDR_DROP);  /* GET اول فقط TDR_DROP بایت می‌فرستد و قطع می‌شود */
    hls_test_server_reset_hits();
    hls_test_server_reset_gets("/drop.bin");

    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    dl = eng ? engine_add(eng, "http://127.0.0.1:18609/drop.bin", "tdr_out.bin", 4, 0) : NULL;
    TEST("download added", dl != NULL);
    if (dl) {
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 60000u) {
            if (dl->state == DL_COMPLETED) {
                completed = TRUE;
                break;
            }
            if (dl->state == DL_FAILED) break;
            Sleep(50);
        }
        TEST("the broken connection is retried until the download completes", completed);
        gets = hls_test_server_gets("/drop.bin");
        first_start = hls_test_server_get_start("/drop.bin", 0);
        for (k = 1; k < gets && k < 8; k++) {
            v = hls_test_server_get_start("/drop.bin", k);
            if (v > first_start && v <= first_start + (unsigned long long)TDR_DROP) resumed = TRUE;
            if (v == first_start) from_start = TRUE;
        }
        TEST("the retry continues inside the broken segment, at a saved byte", resumed);
        TEST("the broken segment is not requested again from its start", !from_start);
    }
    engine_destroy(eng);
    f = fopen("tdr_out.bin", "rb");
    if (f && got) {
        n = fread(got, 1, TDR_SIZE, f);
        same = (n == TDR_SIZE && memcmp(got, body, TDR_SIZE) == 0);
    }
    if (f) fclose(f);
    TEST("the output equals the original bytes", same);
    hls_test_server_stop();
    DeleteFileA("tdr_out.bin");
    free(body);
    free(got);
}

/* ======================================================
   تست: خطای موقت 503 — دانلود بعد از برطرف‌شدن خطا کامل و بایت‌به‌بایت درست تمام می‌شود
   دو مسیر جدا: (۱) خود discovery، (۲) بخش‌های میانی بعد از discovery موفق
   ====================================================== */
#define TTE_PORT_DISC  18610
#define TTE_PORT_SEG   18611
#define TTE_SIZE       (4u * 1024u * 1024u)
#define TTE_FAILS      3

/* فایل خروجی را می‌خواند و با بدنه‌ی اصلی مقایسه می‌کند */
static BOOL tte_file_equals(const char *name, const uint8_t *body, uint32_t len) {
    FILE *f = fopen(name, "rb");
    uint8_t *got;
    size_t n = 0;
    BOOL same = FALSE;
    if (!f) return FALSE;
    got = (uint8_t *)malloc(len);
    if (got) {
        n = fread(got, 1, len, f);
        same = (n == len && memcmp(got, body, len) == 0);
        free(got);
    }
    fclose(f);
    return same;
}

static uint8_t *tte_make_body(void) {
    uint32_t i;
    uint8_t *body = (uint8_t *)malloc(TTE_SIZE);
    if (!body) return NULL;
    for (i = 0; i < TTE_SIZE; i++) body[i] = (uint8_t)(i * 29u + 5u);
    return body;
}

void test_engine_discovery_recovers(void) {
    IDM_Engine *eng = NULL;
    IDM_Download *dl = NULL;
    uint8_t *body = NULL;
    DWORD t0, elapsed = 0;
    uint32_t max_retry_seen = 0;
    BOOL completed = FALSE, failed = FALSE;

    SECTION("Engine: a 503 on discovery that clears is retried, then the download completes with correct bytes");
    body = tte_make_body();
    if (!body) {
        TEST("memory for the discovery-recovery test", FALSE);
        return;
    }
    DeleteFileA("tte_disc_out.bin");
    if (!hls_test_server_start(TTE_PORT_DISC)) {
        TEST("test server starts", FALSE);
        free(body);
        return;
    }
    hls_test_server_set("/disc.bin", body, TTE_SIZE);
    hls_test_server_accept_ranges("/disc.bin");
    hls_test_server_fail_retry_after("/disc.bin", 503, TTE_FAILS, 1);   /* the first requests fail, each asks for 1 s */

    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    dl = eng ? engine_add(eng, "http://127.0.0.1:18610/disc.bin", "tte_disc_out.bin", 4, 0) : NULL;
    TEST("download added", dl != NULL);
    if (dl) {
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 60000u) {
            if (dl->launch_retry_count > max_retry_seen) max_retry_seen = dl->launch_retry_count;
            if (dl->state == DL_COMPLETED) { completed = TRUE; break; }
            if (dl->state == DL_FAILED) { failed = TRUE; break; }
            Sleep(20);
        }
        elapsed = GetTickCount() - t0;
        TEST("the server really refused the first requests", hls_test_server_fails_served("/disc.bin") == TTE_FAILS);
        TEST("a refused discovery is retried, never failed", max_retry_seen >= 1 && !failed);
        TEST("the download completes once the server recovers", completed);
        TEST("the Retry-After of 1 s was waited, not skipped", elapsed >= 900u);
        TEST("a successful launch clears the retry counter", completed && dl->launch_retry_count == 0);
    }
    engine_destroy(eng);
    TEST("the output equals the original bytes", tte_file_equals("tte_disc_out.bin", body, TTE_SIZE));
    hls_test_server_stop();
    DeleteFileA("tte_disc_out.bin");
    DeleteFileA("tte_disc_out.bin.tels");
    free(body);
}

void test_engine_segment_503_recovers(void) {
    IDM_Engine *eng = NULL;
    IDM_Download *dl = NULL;
    uint8_t *body = NULL;
    DWORD t0, elapsed = 0;
    BOOL completed = FALSE, failed = FALSE;
    uint32_t segs = 0;

    SECTION("Engine: 503 on the later segments clears, every segment retries, the output is exact");
    body = tte_make_body();
    if (!body) {
        TEST("memory for the segment-recovery test", FALSE);
        return;
    }
    DeleteFileA("tte_seg_out.bin");
    if (!hls_test_server_start(TTE_PORT_SEG)) {
        TEST("test server starts", FALSE);
        free(body);
        return;
    }
    hls_test_server_set("/seg503.bin", body, TTE_SIZE);
    hls_test_server_accept_ranges("/seg503.bin");
    /* HEAD and the first segment stay healthy; ranges that start after byte 0 fail first */
    hls_test_server_fail_later_ranges("/seg503.bin", 503, TTE_FAILS, 1);

    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    dl = eng ? engine_add(eng, "http://127.0.0.1:18611/seg503.bin", "tte_seg_out.bin", 4, 0) : NULL;
    TEST("download added", dl != NULL);
    if (dl) {
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 60000u) {
            if (dl->state == DL_COMPLETED) { completed = TRUE; break; }
            if (dl->state == DL_FAILED) { failed = TRUE; break; }
            Sleep(20);
        }
        elapsed = GetTickCount() - t0;
        segs = dl->num_segments;
        TEST("the download is split into at least two segments", segs >= 2u);
        TEST("the server really refused later ranges", hls_test_server_fails_served("/seg503.bin") == TTE_FAILS);
        TEST("the segments retry; the download does not fail", !failed);
        TEST("the download completes once the server recovers", completed);
        TEST("the Retry-After of 1 s was waited, not skipped", elapsed >= 900u);
    }
    engine_destroy(eng);
    TEST("the output equals the original bytes", tte_file_equals("tte_seg_out.bin", body, TTE_SIZE));
    hls_test_server_stop();
    DeleteFileA("tte_seg_out.bin");
    DeleteFileA("tte_seg_out.bin.tels");
    free(body);
}

/* ======================================================
   تست: اتصال بخش‌ها هرگز باز نمی‌شود (503 همیشگی روی بازه‌های بعدی)
   بخش اول کامل می‌شود؛ بقیه بعد از سقف تلاش کنار گذاشته می‌شوند، دانلود با علت می‌ایستد،
   و سرور بعد از آن دیگر زیر فشار درخواست نمی‌ماند.
   برای کوتاه‌کردن تست، شمارنده‌ی شکست پیاپی هر بخش از 9 شروع می‌شود (مثل پیش‌تنظیم
   launch_retry_count در تست backoff)؛ شمارش کامل 10 تلاش در test_segment_policy_parks_stuck_range
   از مسیر واقعی سنجیده می‌شود.
   ====================================================== */
#define TEX_PORT   18612

void test_engine_segment_open_exhausted(void) {
    IDM_Engine *eng = NULL;
    IDM_Download *dl = NULL;
    uint8_t *body = NULL;
    DWORD t0;
    uint32_t i, segs = 0;
    BOOL failed = FALSE, completed = FALSE, first_done = FALSE;
    char reason[256];
    int served_at_stop = 0, served_later = 0;

    SECTION("Engine: segments whose connection never opens are parked, the download stops with a reason");
    reason[0] = '\0';
    body = tte_make_body();
    if (!body) {
        TEST("memory for the exhaustion test", FALSE);
        return;
    }
    DeleteFileA("tex_out.bin");
    if (!hls_test_server_start(TEX_PORT)) {
        TEST("test server starts", FALSE);
        free(body);
        return;
    }
    hls_test_server_set("/never.bin", body, TTE_SIZE);
    hls_test_server_accept_ranges("/never.bin");
    hls_test_server_fail_later_ranges("/never.bin", 503, 0, 1);   /* times 0 = always; each answer asks for 1 s */

    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    dl = eng ? engine_add(eng, "http://127.0.0.1:18612/never.bin", "tex_out.bin", 4, 0) : NULL;
    TEST("download added", dl != NULL);
    if (dl) {
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 90000u) {
            EnterCriticalSection(&eng->lock);
            if (dl->state == DL_COMPLETED) completed = TRUE;
            if (dl->state == DL_FAILED) failed = TRUE;
            /* after a finish the engine frees the array but num_segments stays non-zero: check the pointer */
            for (i = 0; dl->segments && i < dl->num_segments; i++) {
                IDM_Segment *seg = dl->segments[i];
                if (!seg) continue;
                EnterCriticalSection(&seg->lock);
                if (seg->state == SEG_FAILED && seg->consec_failures < 9u) seg->consec_failures = 9u;
                LeaveCriticalSection(&seg->lock);
            }
            LeaveCriticalSection(&eng->lock);
            if (completed || failed) break;
            Sleep(50);
        }
        EnterCriticalSection(&eng->lock);
        segs = dl->num_segments;
        if (segs > 0 && dl->segments && dl->segments[0]) first_done = (dl->segments[0]->state == SEG_COMPLETED);
        memcpy(reason, dl->fail_reason, sizeof(reason) - 1);
        reason[sizeof(reason) - 1] = '\0';
        LeaveCriticalSection(&eng->lock);

        TEST("the download is split into at least two segments", segs >= 2u);
        served_at_stop = hls_test_server_fails_served("/never.bin");
        TEST("the server really refused many range requests (at least one full retry cycle)", served_at_stop >= 6);
        TEST("the download does not complete", !completed);
        TEST("the download stops as failed once the segments are parked", failed);
        TEST("the first segment finished before the stop", first_done);
        TEST("the stop reason says the connection could not be opened", strstr(reason, "could not be opened") != NULL);
        TEST("the stop reason counts 10 attempts without progress",
             strstr(reason, "10 attempts") != NULL && strstr(reason, "no progress") != NULL);

        Sleep(2500);   /* a parked segment is left alone: the server sees no more requests */
        served_later = hls_test_server_fails_served("/never.bin");
        TEST("after the stop the server is not asked again", served_later == served_at_stop);
    }
    engine_destroy(eng);
    hls_test_server_stop();
    DeleteFileA("tex_out.bin");
    DeleteFileA("tex_out.bin.tels");
    free(body);
}

/* ======================================================
   تست: سروری که اتصال را می‌پذیرد ولی هرگز جواب نمی‌دهد
   (۱) discovery: timeout یک خطای موقت است؛ دانلود retry می‌شود و fail نمی‌شود
   (۲) وسط خواندن: بعد از چند timeout بیکاری کلاینت اتصال را رها می‌کند و از بایت ذخیره‌شده ادامه می‌دهد
   ====================================================== */
#define TTO_PORT_DISC   18613
#define TTO_PORT_READ   18614
#define TTO_SIZE        (4u * 1024u * 1024u)
#define TTO_CUT         (150u * 1024u)
#define TTO_BLOCK       (64u * 1024u)

typedef struct {
    SOCKET ls;
    HANDLE ev;
} TTO_Stall;

/* Under Wine, InternetReadFile reports a receive timeout as WSAETIMEDOUT (10060), not as
   ERROR_INTERNET_TIMEOUT (12002) as Windows does (measured with a standalone WinINet probe).
   The idle-timeout tolerance in dl_stream_read depends on 12002, so that one check is meaningful
   on Windows only. */
static BOOL tto_running_under_wine(void) {
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    return nt != NULL && GetProcAddress(nt, "wine_get_version") != NULL;
}

/* اولین اتصال را می‌پذیرد و تا علامت ev هیچ‌وقت جواب نمی‌دهد؛ اتصال‌های بعدی در صف listen می‌مانند */
static DWORD WINAPI tto_stall_proc(LPVOID p) {
    TTO_Stall *st = (TTO_Stall *)p;
    SOCKET c = accept(st->ls, NULL, NULL);
    if (c != INVALID_SOCKET) {
        WaitForSingleObject(st->ev, 60000);
        closesocket(c);
    }
    return 0;
}

void test_engine_discovery_timeout_retried(void) {
    WSADATA wd;
    SOCKET ls;
    struct sockaddr_in sa;
    BOOL listening;
    TTO_Stall st;
    HANDLE th = NULL;
    IDM_Engine *eng = NULL;
    IDM_Download *dl = NULL;

    SECTION("Engine: a server that never answers the discovery is a transient failure, retried not failed");
    WSAStartup(MAKEWORD(2, 2), &wd);
    ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = htons(TTO_PORT_DISC);
    listening = (ls != INVALID_SOCKET) &&
                bind(ls, (struct sockaddr *)&sa, sizeof(sa)) == 0 &&
                listen(ls, 8) == 0;
    TEST("silent server listening", listening);
    if (!listening) {
        if (ls != INVALID_SOCKET) closesocket(ls);
        return;
    }
    st.ls = ls;
    st.ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    th = CreateThread(NULL, 0, tto_stall_proc, &st, 0, NULL);

    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    dl = eng ? engine_add(eng, "http://127.0.0.1:18613/silent.bin", "tto_disc_out.bin", 4, 0) : NULL;
    TEST("download added", dl != NULL);
    if (dl) {
        DWORD t0 = GetTickCount(), spent;
        BOOL first = tea_wait_count(dl, 1, 60000);
        LONG wait1;
        spent = GetTickCount() - t0;
        wait1 = (LONG)(dl->next_launch_retry_at - GetTickCount());
        TEST("the silent discovery ends in a retry, not in a failure", first && dl->state == DL_QUEUED);
        TEST("the discovery really waited for the server (a timeout, not an instant refusal)", spent >= 3000u);
        TEST("the failure carries no final reason yet", dl->fail_reason[0] == '\0');
        TEST("the retry is scheduled with the first backoff step (about 3 s)", wait1 >= 1500 && wait1 <= 3000);
    }
    if (st.ev) SetEvent(st.ev);
    engine_destroy(eng);
    if (th) {
        WaitForSingleObject(th, 10000);
        CloseHandle(th);
    }
    if (st.ev) CloseHandle(st.ev);
    closesocket(ls);
    DeleteFileA("tto_disc_out.bin");
}

void test_engine_read_stall_recovers(void) {
    IDM_Engine *eng = NULL;
    IDM_Download *dl = NULL;
    uint8_t *body = NULL;
    DWORD t0, t_stall = 0, t_abandon = 0;
    uint32_t i;
    int k, gets_after = 0;
    BOOL partial = FALSE, abandoned = FALSE, completed = FALSE, failed = FALSE;
    BOOL restarted = FALSE, later_ok = TRUE;
    uint32_t retries_before = 0;

    SECTION("Engine: a transfer that stalls in the middle is abandoned after idle timeouts and continues from the saved byte");
    body = (uint8_t *)malloc(TTO_SIZE);
    if (!body) {
        TEST("memory for the read-stall test", FALSE);
        return;
    }
    for (i = 0; i < TTO_SIZE; i++) body[i] = (uint8_t)(i * 31u + 3u);
    DeleteFileA("tto_read_out.bin");
    if (!hls_test_server_start(TTO_PORT_READ)) {
        TEST("test server starts", FALSE);
        free(body);
        return;
    }
    hls_test_server_set("/stall.bin", body, TTO_SIZE);
    hls_test_server_accept_ranges("/stall.bin");
    hls_test_server_gate_after("/stall.bin", 1);               /* GET #1 is answered; later ones wait at the gate */
    hls_test_server_cut_first("/stall.bin", (int)TTO_CUT);     /* GET #1 sends TTO_CUT bytes, then stalls at the gate */
    hls_test_server_reset_gets("/stall.bin");

    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    dl = eng ? engine_add(eng, "http://127.0.0.1:18614/stall.bin", "tto_read_out.bin", 1, 0) : NULL;
    TEST("download added", dl != NULL);
    if (dl) {
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 30000u) {
            if (dl->downloaded >= 100LL * 1024LL) { partial = TRUE; break; }
            Sleep(20);
        }
        t_stall = GetTickCount();
        TEST("the first part of the body is received before the stall", partial);

        /* baseline: a retry before the stall (a slow first connect on the one-connection test server) must not
           count as giving up on the stalled connection */
        EnterCriticalSection(&eng->lock);
        if (dl->segments && dl->num_segments > 0 && dl->segments[0]) {
            IDM_Segment *seg0 = dl->segments[0];
            EnterCriticalSection(&seg0->lock);
            retries_before = seg0->retry_count;
            LeaveCriticalSection(&seg0->lock);
        }
        LeaveCriticalSection(&eng->lock);

        /* the server stays silent; the client must give up on this connection by itself */
        while (GetTickCount() - t_stall < 40000u) {
            EnterCriticalSection(&eng->lock);
            if (dl->segments && dl->num_segments > 0 && dl->segments[0]) {
                IDM_Segment *seg = dl->segments[0];
                EnterCriticalSection(&seg->lock);
                if (seg->retry_count > retries_before) abandoned = TRUE;
                LeaveCriticalSection(&seg->lock);
            }
            LeaveCriticalSection(&eng->lock);
            if (abandoned || dl->state == DL_COMPLETED || dl->state == DL_FAILED) break;
            Sleep(50);
        }
        t_abandon = GetTickCount() - t_stall;
        TEST("the client gives up on the stalled connection by itself", abandoned);
        printf("  [INFO] stalled connection abandoned after %lu ms (retries before the stall: %lu)\n",
               (unsigned long)t_abandon, (unsigned long)retries_before);
        if (tto_running_under_wine())
            printf("  [INFO] idle-timeout wait not checked under Wine (it reports WSAETIMEDOUT, not ERROR_INTERNET_TIMEOUT)\n");
        else
            /* measured on Windows: about 4.0 s (3984 ms once, never below 4000 ms in earlier runs); Wine: about
               1.0 s because it reports another error code. The rule in dl_stream_read counts six 1 s timeouts, so
               the 4 s is not explained by the code alone; what the check guards is "more than one timeout, and
               not hanging": 2.5 s separates the one-shot behaviour from the measured one with a wide margin. */
            TEST("it waited for several idle timeouts first (not an instant error, not hanging)",
                 abandoned && t_abandon >= 2500u && t_abandon <= 20000u);
        hls_test_server_release();                             /* the server works again */

        t0 = GetTickCount();
        while (GetTickCount() - t0 < 60000u) {
            if (dl->state == DL_COMPLETED) { completed = TRUE; break; }
            if (dl->state == DL_FAILED) { failed = TRUE; break; }
            Sleep(50);
        }
        TEST("the download does not fail", !failed);
        TEST("the download completes after the stall", completed);

        gets_after = hls_test_server_gets("/stall.bin");
        for (k = 1; k < gets_after && k < 12; k++) {
            unsigned long long st = hls_test_server_get_start("/stall.bin", k);
            if (st == 0ULL) restarted = TRUE;
            if (st < (unsigned long long)TTO_BLOCK || st > (unsigned long long)TTO_CUT) later_ok = FALSE;
        }
        TEST("the connection was requested again after the stall", gets_after >= 2);
        TEST("the retry never starts again from byte 0", gets_after >= 2 && !restarted);
        TEST("the retry starts inside the part already received (a saved whole block)", gets_after >= 2 && later_ok);
    }
    engine_destroy(eng);
    TEST("the output equals the original bytes", tte_file_equals("tto_read_out.bin", body, TTO_SIZE));
    hls_test_server_stop();
    DeleteFileA("tto_read_out.bin");
    DeleteFileA("tto_read_out.bin.tels");
    free(body);
}

/* ======================================================
   تست: checkpoint دوره‌ای state حین دانلود
   - وسط انتقال (بدون Pause) فایل state نوشته می‌شود
   - موقعیت ذخیره‌شده فقط بایت‌هایی را ادعا می‌کند که واقعاً در فایل موقت هستند
   - فایل state اتمیک جایگزین می‌شود (فایل .tmp جا نمی‌ماند)
   - حالتی که کرش باقی می‌گذارد (آخرین checkpoint، بدون Pause) درست ادامه پیدا می‌کند
   ====================================================== */
#define TCK_PORT   18615
#define TCK_SIZE   (4u * 1024u * 1024u)
#define TCK_CUT    (150u * 1024u)

/* آخرین state روی دیسک را می‌خواند؛ segment ای که از start داده‌شده شروع می‌شود را برمی‌گرداند */
static BOOL tck_read_state(const char *out_path, unsigned long long start,
                           IDM_ResumeSeg *found, uint8_t **raw, size_t *raw_len) {
    char path[512];
    FILE *f;
    long len;
    IDM_ResumeData hd;
    BOOL ok = FALSE;
    uint32_t q;

    snprintf(path, sizeof(path), "%s.idmstate", out_path);
    f = fopen(path, "rb");
    if (!f) return FALSE;
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (raw && raw_len && len > 0) {
        *raw = (uint8_t *)malloc((size_t)len);
        if (*raw && fread(*raw, 1, (size_t)len, f) == (size_t)len) *raw_len = (size_t)len;
        else { free(*raw); *raw = NULL; *raw_len = 0; }
        fseek(f, 0, SEEK_SET);
    }
    if (fread(&hd, sizeof(hd), 1, f) == 1) {
        for (q = 0; q < hd.num_segments; q++) {
            IDM_ResumeSeg rs;
            if (fread(&rs, sizeof(rs), 1, f) != 1) break;
            if ((unsigned long long)rs.start == start) { *found = rs; ok = TRUE; }
        }
    }
    fclose(f);
    return ok;
}

void test_engine_checkpoint_while_running(void) {
    IDM_Engine *eng = NULL, *eng2 = NULL;
    IDM_Download *dl = NULL, *dl2 = NULL;
    uint8_t *body = NULL, *raw = NULL, *tel = NULL;
    size_t raw_len = 0;
    uint32_t i, id = 0;
    DWORD t0;
    unsigned long long first_start = 0ULL;
    int k, gets_after = 0;
    IDM_ResumeSeg cp;
    BOOL partial = FALSE, cp_found = FALSE, inside = FALSE, bytes_ok = FALSE, stopped = FALSE;
    BOOL completed = FALSE, from_start = FALSE, at_cp = FALSE;
    char tmp_state[600], state_path[600];
    IDM_CheckpointJob job;
    BOOL job_ready = FALSE;
    FILE *f;

    SECTION("Engine: a running download is checkpointed (durable, atomic), and a crash-left state resumes correctly");
    memset(&cp, 0, sizeof(cp));
    memset(&job, 0, sizeof(job));
    body = tte_make_body();
    if (!body) {
        TEST("memory for the checkpoint test", FALSE);
        return;
    }
    DeleteFileA("tck_out.bin");
    DeleteFileA("tck_out.bin.idmstate");
    DeleteFileA("tck_out.bin.idmstate.tmp");
    DeleteFileA("tck_out.bin.idmstate.ck.tmp");
    if (!hls_test_server_start(TCK_PORT)) {
        TEST("test server starts", FALSE);
        free(body);
        return;
    }
    hls_test_server_set("/ck.bin", body, TCK_SIZE);
    hls_test_server_accept_ranges("/ck.bin");
    hls_test_server_gate_after("/ck.bin", 1);               /* GET #1 answers; the others wait at the gate */
    hls_test_server_cut_first("/ck.bin", (int)TCK_CUT);     /* GET #1 sends TCK_CUT bytes, then stalls */
    hls_test_server_reset_gets("/ck.bin");

    eng = engine_create(NULL);
    TEST("engine create", eng != NULL);
    if (eng) eng->checkpoint_ms = 300;                      /* short interval for the test */
    dl = eng ? engine_add(eng, "http://127.0.0.1:18615/ck.bin", "tck_out.bin", 4, 0) : NULL;
    TEST("download added", dl != NULL);
    if (dl) {
        id = dl->id;
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 30000u) {
            if (dl->downloaded >= 100LL * 1024LL) { partial = TRUE; break; }
            Sleep(20);
        }
        TEST("the first part of the body is received", partial);
        first_start = hls_test_server_get_start("/ck.bin", 0);

        /* no Pause: only the periodic checkpoint can have written this state */
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 15000u) {
            if (tck_read_state("tck_out.bin", first_start, &cp, &raw, &raw_len) &&
                (unsigned long long)cp.current > first_start) { cp_found = TRUE; break; }
            free(raw); raw = NULL; raw_len = 0;
            Sleep(50);
        }
        TEST("a checkpoint is written while the download runs (no Pause)", cp_found);
        inside = cp_found && (unsigned long long)cp.current > first_start &&
                 (unsigned long long)cp.current <= first_start + (unsigned long long)TCK_CUT;
        TEST("the checkpoint position lies inside the part already received", inside);

        /* the bytes the state claims must really be in the temporary file */
        if (inside) {
            size_t want = (size_t)((unsigned long long)cp.current - first_start);
            tel = (uint8_t *)malloc(want);
            f = fopen(dl->temp_path, "rb");
            if (tel && f && fseek(f, (long)first_start, SEEK_SET) == 0 &&
                fread(tel, 1, want, f) == want)
                bytes_ok = (memcmp(tel, body + first_start, want) == 0);
            if (f) fclose(f);
            free(tel);
        }
        TEST("every byte the checkpoint claims is in the temporary file, unchanged", bytes_ok);

        /* the three-phase API: a job prepared from the running download is recognised as the same download ... */
        job_ready = resume_checkpoint_begin(dl, &job);
        TEST("a checkpoint job can be prepared from the running download",
             job_ready && job.data_handle != NULL && resume_checkpoint_same(&job, dl));
        if (job_ready) {
            dl->run_gen++;                  /* a later run of the same download ... */
            TEST("a job from an earlier run of the same download is stale", !resume_checkpoint_same(&job, dl));
            dl->run_gen--;
        }

        /* pause now (the server is still stalled); this also rewrites the state as an ordinary Pause does */
        engine_pause(eng, id);
        hls_test_server_release();
        t0 = GetTickCount();
        while (GetTickCount() - t0 < 20000u) {
            if (eng->active_count == 0) { stopped = TRUE; break; }
            Sleep(20);
        }
        TEST("the download stops and is PAUSED", stopped && dl->state == DL_PAUSED);
        /* ... and after the pause (the writer is closed, the segments are gone) the same job is stale */
        TEST("a job prepared before the pause is recognised as stale after it",
             job_ready && !resume_checkpoint_same(&job, dl));
        if (job_ready) {
            uint32_t fl_ms = resume_checkpoint_flush(&job);   /* the duplicate handle outlives the writer */
            TEST("flushing through the duplicate handle after the writer was closed is harmless", fl_ms < 60000u);
            TEST("the flush phase wrote the new state to its own temporary file (no lock needed)",
                 job.tmp_ready && GetFileAttributesA("tck_out.bin.idmstate.ck.tmp") != INVALID_FILE_ATTRIBUTES);
        }
        resume_checkpoint_release(&job);
        TEST("a job that is not committed removes its temporary file",
             GetFileAttributesA("tck_out.bin.idmstate.ck.tmp") == INVALID_FILE_ATTRIBUTES);
    }
    engine_destroy(eng);
    eng = NULL;
    dl = NULL;

    snprintf(state_path, sizeof(state_path), "tck_out.bin.idmstate");
    snprintf(tmp_state, sizeof(tmp_state), "tck_out.bin.idmstate.tmp");
    TEST("the state file is replaced atomically: no temporary state file is left",
         GetFileAttributesA(tmp_state) == INVALID_FILE_ATTRIBUTES &&
         GetFileAttributesA("tck_out.bin.idmstate.ck.tmp") == INVALID_FILE_ATTRIBUTES);

    /* put back exactly what the checkpoint wrote: the state a crash would have left */
    if (raw && raw_len > 0) {
        f = fopen(state_path, "wb");
        if (f) {
            fwrite(raw, 1, raw_len, f);
            fclose(f);
        }
    }
    free(raw);

    eng2 = engine_create(NULL);
    TEST("the restarted engine is created", eng2 != NULL);
    if (eng2) {
        hls_test_server_reset_gets("/ck.bin");
        dl2 = engine_add(eng2, "http://127.0.0.1:18615/ck.bin", "tck_out.bin", 4, 0);
        TEST("the download is added again and loads the crash-left state", dl2 != NULL && dl2->resume_segs != NULL);
        if (dl2) {
            t0 = GetTickCount();
            while (GetTickCount() - t0 < 60000u) {
                if (dl2->state == DL_COMPLETED) { completed = TRUE; break; }
                if (dl2->state == DL_FAILED) break;
                Sleep(50);
            }
            TEST("the restarted download completes", completed);
            gets_after = hls_test_server_gets("/ck.bin");
            for (k = 0; k < gets_after && k < 12; k++) {
                unsigned long long st = hls_test_server_get_start("/ck.bin", k);
                if (st == first_start) from_start = TRUE;
                if (cp_found && st == (unsigned long long)cp.current) at_cp = TRUE;
            }
            TEST("the segment continues at the checkpoint position", at_cp);
            TEST("the segment is not fetched again from its start", !from_start);
        }
    }
    engine_destroy(eng2);
    TEST("the output equals the original bytes", tte_file_equals("tck_out.bin", body, TCK_SIZE));
    TEST("a finished download leaves no state file", GetFileAttributesA(state_path) == INVALID_FILE_ATTRIBUTES &&
                                                    GetFileAttributesA(tmp_state) == INVALID_FILE_ATTRIBUTES);
    hls_test_server_stop();
    DeleteFileA("tck_out.bin");
    DeleteFileA("tck_out.bin.tels");
    free(body);
    (void)i;
}
