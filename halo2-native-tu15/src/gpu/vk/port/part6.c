static void query_error(const char *operation, HRESULT hr)
{
    gpu_d3d11_check_device(s_dev, hr, operation);
    fprintf(stderr, "[GPU-D3D11] %s failed 0x%08lX (device removed reason 0x%08lX);"
                    " cannot safely complete outstanding GPU work\n",
            operation, (unsigned long)hr,
            (unsigned long)ID3D11Device_GetDeviceRemovedReason(s_dev));
    fflush(stderr);
    abort();
}

static VkrQuery *query_create(D3D11_QUERY type)
{
    HRESULT hr;
    D3D11_QUERY_DESC qd;
    VkrQuery *q = NULL;
    qd.Query = type;
    qd.MiscFlags = 0;
    hr = ID3D11Device_CreateQuery(s_dev, &qd, &q);
    if (FAILED(hr))
        query_error("CreateQuery", hr);
    return q;
}

/* perf12 debug, RECOMP_DEBUG_ZEQ=1: before each depth-EQUAL vertex-program
 * draw, count its samples under EQUAL, LESS_EQUAL and GREATER_EQUAL with
 * colour, depth and stencil writes off. LE-EQ is the number of pixels whose
 * depth comes out strictly nearer than the depth already stored, which for a
 * multi-pass light/decal over the same geometry is a mismatch (z-fight);
 * GE-EQ also counts honestly occluded pixels. Runs only in the two frames a
 * RECOMP_DEBUG_PROBE trigger arms (needs RECOMP_DEBUG_PROBE set). Slow (synchronous queries);
 * also adds to any guest occlusion query open at the time. */
static int zeq_enabled(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_DEBUG_ZEQ");
        on = e && e[0] == '1';
    }
    return on;
}

static RBlend *s_zeq_blend;
static uint64_t s_zeq_tot[3];
static unsigned s_zeq_draws, s_zeq_bad, s_zeq_gen;

static uint64_t zeq_count(const Nv2aRenderState *rs, uint32_t func, UINT n, UINT start)
{
    Nv2aRenderState c = *rs;
    RDepth *ds;
    VkrQuery *q;
    UINT64 v = 0;
    c.depth_func = func;
    c.depth_write = 0;
    c.stencil_write_mask = 0;
    ds = get_ds(&c, 1);
    if (!ds) return 0;
    q = query_create(D3D11_QUERY_OCCLUSION);
    if (!q) return 0;
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, ds, s_fragment.stencil);
    ID3D11DeviceContext_Begin(s_ctx, (ID3D11Asynchronous *)q);
    ID3D11DeviceContext_DrawIndexed(s_ctx, n, start, 0);
    ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)q);
    while (ID3D11DeviceContext_GetData(s_ctx, (ID3D11Asynchronous *)q, &v, sizeof v, 0) == S_FALSE)
        ;
    ID3D11Query_Release(q);
    return v;
}

static void zeq_measure(const Nv2aRenderState *rs, UINT n, UINT start)
{
    uint64_t eq, le, ge;
    if (!s_zeq_blend) {
        D3D11_BLEND_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.RenderTarget[0].RenderTargetWriteMask = 0;
        if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bd, &s_zeq_blend)))
            return;
    }
    if (s_zeq_gen != s_gen) {
        if (s_zeq_draws)
            fprintf(stderr, "[ZEQ] frame %u: %u equal-depth draws, %u with near misses;"
                            " samples eq %llu, nearer %llu, farther-or-hidden %llu\n",
                    s_zeq_gen, s_zeq_draws, s_zeq_bad, (unsigned long long)s_zeq_tot[0],
                    (unsigned long long)s_zeq_tot[1], (unsigned long long)s_zeq_tot[2]);
        s_zeq_gen = s_gen;
        s_zeq_draws = s_zeq_bad = 0;
        memset(s_zeq_tot, 0, sizeof s_zeq_tot);
    }
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_zeq_blend, s_fragment.factor, UINT_MAX);
    eq = zeq_count(rs, 0x202, n, start);
    le = zeq_count(rs, 0x203, n, start);
    ge = zeq_count(rs, 0x206, n, start);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_fragment.blend, s_fragment.factor, UINT_MAX);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, s_fragment.depth, s_fragment.stencil);
    s_zeq_draws++;
    s_zeq_tot[0] += eq;
    s_zeq_tot[1] += le > eq ? le - eq : 0;
    s_zeq_tot[2] += ge > eq ? ge - eq : 0;
    if (le > eq) s_zeq_bad++;
#ifdef RECOMP_DEBUG_TOOLS
    if (s_dl_rec) {
        s_dl_rec->has_zeq = 1;
        s_dl_rec->zeq_eq = eq;
        s_dl_rec->zeq_le = le > eq ? le - eq : 0;
        s_dl_rec->zeq_ge = ge > eq ? ge - eq : 0;
    }
#endif
}
/* debug: in the probe window, describe (and dump level 0 of) the view bound
 * to pixel-shader slot 0 before a draw. RECOMP_DEBUG_PROBE_SRV=1. */
static void probe_srv(uint32_t seq)
{
    VkImageView srv = NULL;
    ID3D11Resource *res = NULL;
    VkrImage *tex = NULL, *st = NULL;
    D3D11_TEXTURE2D_DESC td;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11DeviceContext_PSGetShaderResources(s_ctx, 0, 1, &srv);
    if (!srv) { fprintf(stderr, "[PROBE] draw %u srv0 none\n", seq); return; }
    ID3D11ShaderResourceView_GetDesc(srv, &vd);
    ID3D11ShaderResourceView_GetResource(srv, &res);
    if (res && SUCCEEDED(ID3D11Resource_QueryInterface(res, &IID_ID3D11Texture2D, (void **)&tex))) {
        ID3D11Texture2D_GetDesc(tex, &td);
        fprintf(stderr, "[PROBE] draw %u srv0 %ux%u fmt %u view fmt %u mips %u/%u most_detailed %u\n",
                seq, td.Width, td.Height, td.Format, vd.Format, td.MipLevels,
                vd.Texture2D.MipLevels, vd.Texture2D.MostDetailedMip);
        td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0;
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &st))) {
            ID3D11DeviceContext_CopySubresourceRegion(s_ctx, (ID3D11Resource *)st, 0, 0, 0, 0,
                                                      res, vd.Texture2D.MostDetailedMip, NULL);
            if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)st, 0,
                                                  D3D11_MAP_READ, 0, &m))) {
                const char *dir = getenv("RECOMP_DEBUG_PROBE_DIR");
                char p[512];
                FILE *f;
                UINT rows = td.Format >= 70 && td.Format <= 84 ? (td.Height + 3) / 4 : td.Height;
                snprintf(p, sizeof p, "%s\\srv_%u_%05u_f%u_%ux%u_p%u.bin", dir ? dir : ".",
                         s_gen, seq, td.Format, td.Width, td.Height, m.RowPitch);
                f = fopen(p, "wb");
                if (f) { fwrite(m.pData, 1, (size_t)m.RowPitch * rows, f); fclose(f); }
                ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)st, 0);
            }
            ID3D11Texture2D_Release(st);
        }
        ID3D11Texture2D_Release(tex);
    }
    if (res) ID3D11Resource_Release(res);
    ID3D11ShaderResourceView_Release(srv);
}
static VkrQuery *query_get(void)
{
    return s_q_free ? s_q_pool[--s_q_free] : query_create(D3D11_QUERY_OCCLUSION);
}

static void query_put(VkrQuery *q)
{
    if (s_q_free < MAX_QUERIES)
        s_q_pool[s_q_free++] = q;
    else
        ID3D11Query_Release(q);
}

static VkrQuery *event_get(void)
{
    return s_event_free ? s_event_pool[--s_event_free] : query_create(D3D11_QUERY_EVENT);
}

static void event_put(VkrQuery *q)
{
    if (s_event_free < MAX_REPORTS)
        s_event_pool[s_event_free++] = q;
    else
        ID3D11Query_Release(q);
}

#define MAX_GPU_WORK_BATCHES 8
#define MAX_GPU_WORK_OPERATIONS 128
static VkrQuery *s_work_events[MAX_GPU_WORK_BATCHES];
static struct {
    uint32_t address, value;
} s_work_release[MAX_GPU_WORK_BATCHES];
static unsigned s_work_head, s_work_count, s_work_operations;
static unsigned s_work_submitted, s_work_wait_count, s_work_peak;
#ifdef BRUTEFORCE_D3D11_TESTING
static unsigned s_work_test_pending, s_work_test_pending_seen;
#endif

static void d3d_poll_reports(void);

static void publish_semaphore(uint32_t address, uint32_t value)
{
    InterlockedExchange((volatile LONG *)GUEST(address), (LONG)value);
}

static int gpu_work_retire(int wait)
{
    VkrQuery *event = s_work_events[s_work_head];
    BOOL complete;
    HRESULT hr;

    RPZ_BEGIN(rpz_wait);
    if (wait) {
        s_st.work_waits++;
        s_work_wait_count++;
    }
    do {
        complete = FALSE;
        if (scale_test_failure("queue-wait"))
            query_error("GetData(GPU work)", E_FAIL);
        if (scale_test_failure("queue-device"))
            gpu_d3d11_check_device(s_dev, DXGI_ERROR_DEVICE_REMOVED, "waiting for GPU work");
        hr = gpu_d3d11_get_data(s_dev, s_ctx, (ID3D11Asynchronous *)event,
                                &complete, sizeof complete, 0, "waiting for GPU work");
#ifdef BRUTEFORCE_D3D11_TESTING
        if (hr == S_OK && complete && s_work_test_pending) {
            --s_work_test_pending;
            ++s_work_test_pending_seen;
            hr = S_FALSE;
        }
#endif
        if (hr == S_FALSE || (hr == S_OK && !complete)) {
            if (!wait)
                return 0;
            d3d_poll_reports();
            SwitchToThread();
        } else if (hr != S_OK) {
            query_error("GetData(GPU work)", hr);
        }
    } while (hr == S_FALSE || !complete);
    if (wait)
        RPZ_END(RPZ_GPU_WAIT, rpz_wait);
    if (s_work_release[s_work_head].address) {
        publish_semaphore(s_work_release[s_work_head].address, s_work_release[s_work_head].value);
        s_work_release[s_work_head].address = 0;
    }
    event_put(event);
    s_work_events[s_work_head] = NULL;
    s_work_head = (s_work_head + 1) % MAX_GPU_WORK_BATCHES;
    --s_work_count;
    return 1;
}

static void gpu_work_checkpoint(void)
{
    VkrQuery *event;
    unsigned slot;

    if (!s_work_operations)
        return;
    while (s_work_count == MAX_GPU_WORK_BATCHES)
        gpu_work_retire(1);
    if (scale_test_failure("queue-query"))
        query_error("CreateQuery(GPU work)", E_OUTOFMEMORY);
    event = event_get();
    ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)event);
    slot = (s_work_head + s_work_count) % MAX_GPU_WORK_BATCHES;
    s_work_events[slot] = event;
    ++s_work_count;
    ++s_work_submitted;
    ++s_st.work_batches;
    if (s_work_peak < s_work_count)
        s_work_peak = s_work_count;
    s_work_operations = 0;
}

static int s_flush_draws = -1;
static unsigned s_flush_count;

static void gpu_work_begin(void)
{
    gpu_d3d11_check_device(s_dev, S_OK, "submitting GPU work");
    if (s_flush_draws < 0) {
        const char *e = getenv("RECOMP_GPU_FLUSH_DRAWS");
        s_flush_draws = e && *e ? atoi(e) : 128;
    }
    if (s_flush_draws > 0 && ++s_flush_count >= (unsigned)s_flush_draws) {
        s_flush_count = 0;
        if (!rpz_ab_off(32))
            ID3D11DeviceContext_Flush(s_ctx);
    }
    if (s_work_operations >= MAX_GPU_WORK_OPERATIONS)
        gpu_work_checkpoint();
    if (!s_work_operations && s_work_count == MAX_GPU_WORK_BATCHES)
        gpu_work_retire(1);
    ++s_work_operations;
}

static void gpu_work_finish(void)
{
    gpu_work_checkpoint();
    while (s_work_count)
        gpu_work_retire(1);
}

void bruteforce_d3d11_finish(void)
{
    if (s_dev)
        gpu_work_finish();
}

void bruteforce_d3d11_release(uint32_t address, uint32_t value)
{
    if (s_dev) {
        static int async = -1;
        if (async < 0) {
            const char *setting = getenv("RECOMP_GPU_ASYNC_FENCE");
            async = !setting || strcmp(setting, "0") != 0;
        }
        if (async) {
            while (s_work_count && gpu_work_retire(0))
                ;
            gpu_work_checkpoint();
            if (s_work_count) {
                unsigned last = (s_work_head + s_work_count - 1) % MAX_GPU_WORK_BATCHES;
                if (s_work_release[last].address) {
                    /* Keep releases ordered even when two share a draw boundary. */
                    s_work_operations = 1;
                    gpu_work_checkpoint();
                    last = (s_work_head + s_work_count - 1) % MAX_GPU_WORK_BATCHES;
                }
                s_work_release[last].address = address;
                s_work_release[last].value = value;
                return;
            }
        } else {
            gpu_work_finish();
        }
    }
    publish_semaphore(address, value);
}

static double query_divisor(void)
{
    double logical, physical;

    if (!s_cur || !s_cur->w || !s_cur->h)
        return 1.0;
    logical = (double)s_cur->w * s_cur->h;
    physical = (double)s_cur->pw * s_cur->ph;
    return physical > 0.0 ? physical / logical : 1.0;
}

static uint64_t normalize_query_count(UINT64 count, double divisor)
{
    return divisor < 0.999999 || divisor > 1.000001
               ? (uint64_t)((double)count / divisor + 0.5)
               : count;
}

static void query_begin(void)
{
    s_q_active = query_get();
    s_q_active_divisor = query_divisor();
    ID3D11DeviceContext_Begin(s_ctx, (ID3D11Asynchronous *)s_q_active);
}

/* Wait for every ended query and add its count. */
static void query_drain(void)
{
    int i;
    double t0 = qpc_ms();
    RPZ_BEGIN(rpz_q);
    for (i = 0; i < s_q_npending; i++) {
        UINT64 n = 0;
        HRESULT hr;
        do {
            hr = gpu_d3d11_get_data(s_dev, s_ctx, (ID3D11Asynchronous *)s_q_pending[i],
                                    &n, sizeof n, 0, "waiting for visibility query");
            if (hr == S_FALSE)
                SwitchToThread();
        } while (hr == S_FALSE);
        if (hr != S_OK)
            query_error("GetData(occlusion)", hr);
        s_q_total += normalize_query_count(n, s_q_pending_divisor[i]);
#ifdef H2_BUGCAPTURE
        if (s_capstats && s_capz_lines++ < 6000)
            fprintf(stderr, "[CAPZ] g%u query %llu samples / %.3f = %llu\n", s_gen, (unsigned long long)n,
                    s_q_pending_divisor[i], (unsigned long long)normalize_query_count(n, s_q_pending_divisor[i]));
#endif
        query_put(s_q_pending[i]);
    }
    s_q_npending = 0;
    s_q_wait_ms += qpc_ms() - t0;
    RPZ_END(RPZ_GPU_WAIT, rpz_q);
}

static void query_end(void)
{
    if (!s_q_active)
        return;
    ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)s_q_active);
    if (s_q_npending == MAX_QUERIES)
        query_drain();
    s_q_pending[s_q_npending] = s_q_active;
    s_q_pending_divisor[s_q_npending++] = s_q_active_divisor;
    s_q_active = NULL;
}

static int query_suspend_clear(void)
{
    int counting = s_q_active != NULL;
    if (counting)
        query_end();
    return counting;
}

static void query_resume_clear(int counting)
{
    if (counting)
        query_begin();
}

/* Asynchronous visibility reports (the default; RECOMP_GPU_ZPASS=sync turns
 * them off): a report is written into guest memory when its queries
 * complete, polled from the NV2A thread's loop, instead of waiting for the
 * GPU at GET_REPORT. The title sees the result later in time, as it would
 * from the console's GPU, and D3D's own polling waits for it. Waiting at
 * every report kept the CPU and GPU taking turns: on Intel UHD graphics at 1x
 * (Metropolis, standing still) the default went from 45.8 to 54.2 fps. */
typedef struct {
    uint32_t va;
    uint64_t stamp;
    uint64_t prefix;
    int reset;                          /* a clear came before these queries */
    int nq;
    VkrQuery *event;
    VkrQuery *q[MAX_QUERIES];
    double divisor[MAX_QUERIES];
} Report;
static Report *s_rep;                   /* ring of MAX_REPORTS */
static uint32_t s_rep_head, s_rep_tail;
static uint64_t s_rep_running;          /* the count since the last clear, resolved */
static int s_rep_reset_next;
static int s_zpass_async;
static double s_rep_last_flush;

static void report_write(const Report *r, uint64_t count)
{
    uint8_t *at = GUEST(r->va);
    uint32_t c = count > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)count, done = 0;
    memcpy(at, &r->stamp, 8);
    memcpy(at + 8, &c, 4);
    MemoryBarrier();
    memcpy(at + 12, &done, 4);
    s_rep_written++;
#ifdef H2_BUGCAPTURE
    if (s_capstats && s_capz_lines++ < 6000)
        fprintf(stderr, "[CAPZ] g%u report %08X %u\n", s_gen, r->va, c);
#endif
}

static void report_pending(void)
{
    double now = qpc_ms();
    if (now - s_rep_last_flush > 0.25) {
        ID3D11DeviceContext_Flush(s_ctx);
        s_rep_last_flush = now;
    }
    s_rep_flushes++;
}

/* Complete reports in command order, only after all preceding GPU work. */
static void d3d_poll_reports(void)
{
    LONG owner = InterlockedCompareExchange(&s_device_thread, 0, 0);
    if (!owner || (DWORD)owner != GetCurrentThreadId() || !s_rep)
        return;
    while (s_rep_head != s_rep_tail) {
        Report *r = &s_rep[s_rep_head % MAX_REPORTS];
        uint64_t sum = r->prefix;
        BOOL done = FALSE;
        HRESULT hr;
        int i;
        hr = gpu_d3d11_get_data(s_dev, s_ctx, (ID3D11Asynchronous *)r->event, &done,
                                sizeof done, D3D11_ASYNC_GETDATA_DONOTFLUSH,
                                "polling visibility report event");
        if (hr == S_FALSE || (hr == S_OK && !done)) {
            report_pending();
            return;
        }
        if (hr != S_OK)
            query_error("GetData(report event)", hr);
        for (i = 0; i < r->nq; i++) {
            UINT64 n = 0;
            hr = gpu_d3d11_get_data(s_dev, s_ctx, (ID3D11Asynchronous *)r->q[i], &n,
                                    sizeof n, D3D11_ASYNC_GETDATA_DONOTFLUSH,
                                    "polling visibility query");
            if (hr == S_FALSE) {
                report_pending();
                return;
            }
            if (hr != S_OK)
                query_error("GetData(occlusion)", hr);
            sum += normalize_query_count(n, r->divisor[i]);
        }
        if (r->reset)
            s_rep_running = 0;
        s_rep_running += sum;
        report_write(r, s_rep_running);
        for (i = 0; i < r->nq; i++)
            query_put(r->q[i]);
        event_put(r->event);
        s_rep_head++;
    }
}

static void d3d_poll(void)
{
    LONG owner = InterlockedCompareExchange(&s_device_thread, 0, 0);
    if (!owner || (DWORD)owner != GetCurrentThreadId())
        return;
    while (s_work_count && gpu_work_retire(0))
        ;
    d3d_poll_reports();
}

static int d3d_zpass_report(uint32_t report_va, uint64_t stamp)
{
    Report *r;
    int counting = s_q_active != NULL, i;

    if (!s_zpass_async || !s_dev)
        return 0;
    gpu_d3d11_check_device(s_dev, S_OK, "starting visibility report");
    gpu_work_begin();
    if (!s_rep && !(s_rep = (Report *)calloc(MAX_REPORTS, sizeof *s_rep))) {
        fprintf(stderr, "[GPU-D3D11] cannot allocate asynchronous reports; using synchronous queries\n");
        s_zpass_async = 0;
        return 0;
    }
    if (s_rep_tail - s_rep_head == MAX_REPORTS)
        while (s_rep_tail - s_rep_head == MAX_REPORTS) {
            d3d_poll();
            SwitchToThread();
        }
    query_end();
    r = &s_rep[s_rep_tail % MAX_REPORTS];
    r->va = report_va;
    r->stamp = stamp;
    r->prefix = s_q_total;
    r->reset = s_rep_reset_next;
    r->nq = s_q_npending;
    r->event = event_get();
    ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)r->event);
    for (i = 0; i < s_q_npending; i++) {
        r->q[i] = s_q_pending[i];
        r->divisor[i] = s_q_pending_divisor[i];
    }
    s_q_npending = 0;
    s_q_total = 0;
    s_rep_reset_next = 0;
    s_rep_tail++;
    if (counting)
        query_begin();
    d3d_poll();
    return 1;
}

static void d3d_zpass(int op)
{
    if (!ensure_device())
        return;
    gpu_work_begin();
    if (s_zpass_async && op == NV2A_ZPASS_CLEAR) {
        /* Discarded queries may still be in flight, so never reuse them. */
        int counting = s_q_active != NULL, i;
        query_end();
        for (i = 0; i < s_q_npending; i++)
            ID3D11Query_Release(s_q_pending[i]);
        s_q_npending = 0;
        s_q_total = 0;
        s_rep_reset_next = 1;
        if (counting)
            query_begin();
        return;
    }
#ifdef H2_BUGCAPTURE
    if (s_capstats && s_capz_lines++ < 6000)
        fprintf(stderr, "[CAPZ] g%u op %s\n", s_gen, op == NV2A_ZPASS_BEGIN ? "begin" : op == NV2A_ZPASS_END ? "end"
                : op == NV2A_ZPASS_CLEAR ? "clear" : "clear-value");
#endif
    if (op == NV2A_ZPASS_BEGIN) {
        query_end();
        query_begin();
    } else if (op == NV2A_ZPASS_END) {
        query_end();
    } else {                                /* CLEAR_REPORT_VALUE */
        int counting = s_q_active != NULL;
        query_end();
        query_drain();
        s_q_total = 0;
        if (counting)
            query_begin();
    }
}

static uint32_t d3d_zpass_count(void)
{
    int counting = s_q_active != NULL;
    if (!s_dev)
        return 0;
    gpu_d3d11_check_device(s_dev, S_OK, "reading visibility count");
    gpu_work_begin();
    query_end();
    query_drain();
    if (counting)
        query_begin();
    s_q_reads++;
#ifdef H2_BUGCAPTURE
    if (s_capstats && s_capz_lines++ < 6000)
        fprintf(stderr, "[CAPZ] g%u read %llu\n", s_gen, (unsigned long long)s_q_total);
#endif
    return s_q_total > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)s_q_total;
}

/* ---- readback and flip ----------------------------------------------------- */

static VkrImage *s_staging;
static uint32_t s_staging_w, s_staging_h, s_staging_bpp;
static VkrImage *s_readback_resolve;
static VkImageView s_readback_resolve_rtv;
static uint32_t s_readback_resolve_w, s_readback_resolve_h, s_readback_resolve_bpp;
static VkrImage *s_present_shared;
static VkImageView s_present_rtv;
static IDXGIKeyedMutex *s_present_mutex;
static HANDLE s_present_handle;
static uint32_t s_present_w, s_present_h;
static int s_present_unsubmitted, s_present_failed;

typedef struct {
    VkrImage *texture;
    VkImageView rtv;
    IDXGIKeyedMutex *mutex;
    HANDLE handle;
    uint32_t width, height;
} SharedPresent;

static void release_shared_candidate(SharedPresent *present)
{
    if (present->mutex) IDXGIKeyedMutex_Release(present->mutex);
    if (present->rtv) ID3D11RenderTargetView_Release(present->rtv);
    if (present->texture) ID3D11Texture2D_Release(present->texture);
    memset(present, 0, sizeof *present);
}

static void release_shared_present(void)
{
    if (s_present_mutex) IDXGIKeyedMutex_Release(s_present_mutex);
    if (s_present_rtv) ID3D11RenderTargetView_Release(s_present_rtv);
    if (s_present_shared) ID3D11Texture2D_Release(s_present_shared);
    s_present_mutex = NULL;
    s_present_rtv = NULL;
    s_present_shared = NULL;
    s_present_handle = NULL;
    s_present_w = s_present_h = 0;
}

static int create_shared_present(uint32_t width, uint32_t height, SharedPresent *present)
{
    D3D11_TEXTURE2D_DESC td;
    IDXGIResource *resource = NULL;
    HRESULT hr;

    memset(present, 0, sizeof *present);
    memset(&td, 0, sizeof td);
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    hr = scale_test_failure("shared-texture") ? E_OUTOFMEMORY :
         ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &present->texture);
    if (SUCCEEDED(hr))
        hr = scale_test_failure("shared-rtv") ? E_OUTOFMEMORY :
             ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)present->texture,
                                                 NULL, &present->rtv);
    if (SUCCEEDED(hr))
        hr = ID3D11Texture2D_QueryInterface(present->texture, &IID_IDXGIResource,
                                            (void **)&resource);
    if (SUCCEEDED(hr))
        hr = scale_test_failure("shared-handle") ? E_OUTOFMEMORY :
             IDXGIResource_GetSharedHandle(resource, &present->handle);
    if (SUCCEEDED(hr))
        hr = scale_test_failure("shared-mutex") ? E_OUTOFMEMORY :
             ID3D11Texture2D_QueryInterface(present->texture, &IID_IDXGIKeyedMutex,
                                            (void **)&present->mutex);
    if (resource)
        IDXGIResource_Release(resource);
    if (FAILED(hr) || !present->handle) {
        gpu_d3d11_check_device(s_dev, hr, "creating shared presentation texture");
        fprintf(stderr, "[GPU-D3D11] shared presentation texture failed 0x%08lX;"
                        " retaining prior shared resources and CPU presentation\n",
                (unsigned long)hr);
        release_shared_candidate(present);
        return 0;
    }
    present->width = width;
    present->height = height;
    return 1;
}

static void install_shared_present(SharedPresent *present)
{
    release_shared_present();
    s_present_shared = present->texture;
    s_present_rtv = present->rtv;
    s_present_mutex = present->mutex;
    s_present_handle = present->handle;
    s_present_w = present->width;
    s_present_h = present->height;
    memset(present, 0, sizeof *present);
}

static void shared_mutex_error(HRESULT hr, const char *operation)
{
    gpu_d3d11_check_device(s_dev, hr, operation);
    fprintf(stderr, "[GPU-D3D11] %s failed 0x%08lX; shared-frame ownership"
                    " cannot be recovered, stopping\n", operation, (unsigned long)hr);
    fflush(stderr);
    abort();
}

static int reclaim_unsubmitted_present(void)
{
    HRESULT hr;
    if (!s_present_unsubmitted)
        return 1;
    hr = IDXGIKeyedMutex_AcquireSync(s_present_mutex, 1, 0);
    gpu_d3d11_check_device(s_dev, hr, "reclaiming shared frame");
    if (hr == WAIT_TIMEOUT) {
        return 0;
    }
    if (hr != S_OK)
        shared_mutex_error(hr, "reclaiming shared frame");
    hr = IDXGIKeyedMutex_ReleaseSync(s_present_mutex, 0);
    gpu_d3d11_check_device(s_dev, hr, "releasing reclaimed shared frame");
    if (hr != S_OK)
        shared_mutex_error(hr, "releasing reclaimed shared frame");
    s_present_unsubmitted = 0;
    return 1;
}

static int prepare_shared_present(uint32_t width, uint32_t height,
                                  SharedPresent *candidate, int *old_locked)
{
    HRESULT hr;
    memset(candidate, 0, sizeof *candidate);
    *old_locked = 0;
    if (s_present_failed)
        return 0;
    if (s_present_shared && s_present_w == width && s_present_h == height)
        return 1;
    if (!reclaim_unsubmitted_present())
        return 0;
    if (s_present_shared) {
        hr = IDXGIKeyedMutex_AcquireSync(s_present_mutex, 0, 0);
        gpu_d3d11_check_device(s_dev, hr, "resizing shared frame");
        if (hr == WAIT_TIMEOUT) {
            s_st.present_busy++;
            fprintf(stderr, "[GPU-D3D11] shared frame resize deferred: prior frame"
                            " is pending or busy\n");
            return 0;
        }
        if (hr != S_OK)
            shared_mutex_error(hr, "shared frame resize acquire");
        *old_locked = 1;
    }
    return create_shared_present(width, height, candidate);
}

static int release_shared_resize_lock(int *old_locked)
{
    HRESULT hr;
    if (!*old_locked)
        return 1;
    *old_locked = 0;
    hr = IDXGIKeyedMutex_ReleaseSync(s_present_mutex, 0);
    gpu_d3d11_check_device(s_dev, hr, "releasing shared frame resize lock");
    if (hr == S_OK)
        return 1;
    shared_mutex_error(hr, "shared frame resize release");
    return 0;
}

static void publish_shared_present(Surf *sf)
{
    uint32_t width = sf->pw, height = sf->ph;
    SharedPresent candidate;
    int old_locked = 0;
    HRESULT hr;

    s_shared_ok = 0;
    if (!s_direct_present || s_present_failed)
        return;
    if (!reclaim_unsubmitted_present())
        return;
    if (sf->bpp != 4 || sf->pitch != sf->w * 4)
        return;
    if (gpu_scale_requested()) {
        if (gpu_scale_native() && !gpu_scale_fixed_output(NULL, NULL))
            gpu_scale_output_size(&width, &height);
        else
            gpu_present_output_size(&width, &height);
    }
    if (!gpu_present_shared_ready(width, height))
        return;
    if (!prepare_shared_present(width, height, &candidate, &old_locked)) {
        release_shared_resize_lock(&old_locked);
        return;
    }
    if (!release_shared_resize_lock(&old_locked)) {
        release_shared_candidate(&candidate);
        return;
    }
    if (candidate.texture)
        install_shared_present(&candidate);
    /* Wait (up to a refresh) for the presenter to take the previous frame
     * rather than give up at once: a frame that gives up goes out as the
     * 640x480 CPU copy, and at 3x+ those blurry frames between sharp ones
     * read as menu flicker (a test laptop, 2026-11-25). */
    hr = IDXGIKeyedMutex_AcquireSync(s_present_mutex, 0, 20);
    if (scale_test_failure("shared-producer-acquire"))
        hr = E_FAIL;
    if (scale_test_failure("shared-producer-loss"))
        hr = DXGI_ERROR_DEVICE_REMOVED;
    gpu_d3d11_check_device(s_dev, hr, "acquiring producer shared frame");
    if (hr == WAIT_TIMEOUT) {
        s_st.present_busy++;
        return;
    }
    if (hr != S_OK)
        shared_mutex_error(hr, "producer shared frame acquire");
    surf_resolve_raw(sf);
    if (sf->pw == width && sf->ph == height) {
        ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_present_shared,
                                         (ID3D11Resource *)sf->tex);
    } else {
        enum GpuScaleBlitMode mode =
            sf->pw > width || sf->ph > height ? GPU_SCALE_BLIT_BOX
                                              : GPU_SCALE_BLIT_CATMULL_ROM;
        if (!d3d_scale_blit(sf->srv, sf->pw, sf->ph, s_present_rtv, width, height, mode)) {
            fprintf(stderr, "[GPU-D3D11] final scaled presentation resolve failed;"
                            " retaining CPU presentation\n");
            hr = IDXGIKeyedMutex_ReleaseSync(s_present_mutex, 0);
            gpu_d3d11_check_device(s_dev, hr, "releasing failed shared resolve");
            if (hr != S_OK)
                shared_mutex_error(hr, "failed shared resolve release");
            s_present_failed = 1;
            return;
        }
    }
#ifdef RECOMP_DEBUG_TOOLS
    aa_test_trigger();
#endif
    if (halo2_fxaa_enabled() || halo2_smaa_enabled()) {
        /* FXAA and SMAA set their own shaders, constants, samplers and
         * output state and do not put them back. */
        s_pipe.valid = 0;
        s_fragment.valid = 0;
    }
    if (halo2_smaa_enabled())
        halo2_smaa_apply(s_dev, s_ctx, s_present_shared, s_present_rtv, width, height);
    else
        halo2_fxaa_apply(s_dev, s_ctx, s_present_shared, s_present_rtv, width, height);
    ID3D11DeviceContext_Flush(s_ctx);
#ifdef RECOMP_DEBUG_TOOLS
    if (halo2_screenshot_enabled())
        halo2_screenshot_try_copy(s_dev, s_ctx, s_present_shared, width, height,
                                  DXGI_FORMAT_B8G8R8A8_UNORM);
#endif
    hr = IDXGIKeyedMutex_ReleaseSync(s_present_mutex, 1);
    if (scale_test_failure("shared-producer-release"))
        hr = E_FAIL;
    gpu_d3d11_check_device(s_dev, hr, "releasing producer shared frame");
    if (hr != S_OK)
        shared_mutex_error(hr, "producer shared frame release");
    if (gpu_present_submit_shared(s_present_handle, width, height,
                                  xbox_FramebufferWindowNextFrameId())) {
        s_st.present_shared++;
        s_shared_ok = 1;
    }
    else
        s_present_unsubmitted = 1;
}

typedef struct {
    VkrImage *texture;
    VkImageView rtv;
    uint32_t width, height, bpp;
} ReadbackResolve;

static void release_readback_candidate(ReadbackResolve *resolve)
{
    if (resolve->rtv) ID3D11RenderTargetView_Release(resolve->rtv);
    if (resolve->texture) ID3D11Texture2D_Release(resolve->texture);
    memset(resolve, 0, sizeof *resolve);
}

static int create_readback_resolve(const Surf *sf, ReadbackResolve *resolve)
{
    D3D11_TEXTURE2D_DESC td;
    HRESULT hr;

    memset(resolve, 0, sizeof *resolve);
    memset(&td, 0, sizeof td);
    td.Width = sf->w;
    td.Height = sf->h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = surf_format(sf->bpp);
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    hr = scale_test_failure("readback-texture") ? E_OUTOFMEMORY :
         ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &resolve->texture);
    if (SUCCEEDED(hr))
        hr = scale_test_failure("readback-rtv") ? E_OUTOFMEMORY :
             ID3D11Device_CreateRenderTargetView(
                 s_dev, (ID3D11Resource *)resolve->texture, NULL, &resolve->rtv);
    if (FAILED(hr)) {
        gpu_d3d11_check_device(s_dev, hr, "creating scaled readback resolve");
        fprintf(stderr, "[GPU-SCALE] readback resolve creation failed 0x%08lX;"
                        " retaining prior readback resources\n", (unsigned long)hr);
        release_readback_candidate(resolve);
        return 0;
    }
    resolve->width = sf->w;
    resolve->height = sf->h;
    resolve->bpp = sf->bpp;
    return 1;
}

static void install_readback_resolve(ReadbackResolve *resolve)
{
    if (s_readback_resolve_rtv) ID3D11RenderTargetView_Release(s_readback_resolve_rtv);
    if (s_readback_resolve) ID3D11Texture2D_Release(s_readback_resolve);
    s_readback_resolve = resolve->texture;
    s_readback_resolve_rtv = resolve->rtv;
    s_readback_resolve_w = resolve->width;
    s_readback_resolve_h = resolve->height;
    s_readback_resolve_bpp = resolve->bpp;
    memset(resolve, 0, sizeof *resolve);
}

static int create_staging_texture(const Surf *sf, VkrImage **texture)
{
    D3D11_TEXTURE2D_DESC td;
    HRESULT hr;
    *texture = NULL;
    memset(&td, 0, sizeof td);
    td.Width = sf->w; td.Height = sf->h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = surf_format(sf->bpp);
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = scale_test_failure("staging-texture") ? E_OUTOFMEMORY :
         ID3D11Device_CreateTexture2D(s_dev, &td, NULL, texture);
    if (FAILED(hr)) {
        gpu_d3d11_check_device(s_dev, hr, "creating readback texture");
        fprintf(stderr, "[GPU-D3D11] readback texture creation failed 0x%08lX;"
                        " retaining prior readback resources\n", (unsigned long)hr);
        return 0;
    }
    return 1;
}

static void install_staging_texture(VkrImage *texture, const Surf *sf)
{
    if (s_staging) ID3D11Texture2D_Release(s_staging);
    s_staging = texture;
    s_staging_w = sf->w;
    s_staging_h = sf->h;
    s_staging_bpp = sf->bpp;
}

static VkrImage *readback_source(Surf *sf)
{
    surf_resolve(sf);
    if (sf->pw == sf->w && sf->ph == sf->h)
        return sf->tex;
    if (!s_readback_resolve || s_readback_resolve_w != sf->w ||
        s_readback_resolve_h != sf->h || s_readback_resolve_bpp != sf->bpp) {
        ReadbackResolve candidate;
        if (!create_readback_resolve(sf, &candidate))
            return NULL;
        install_readback_resolve(&candidate);
    }
    if (!d3d_scale_blit(sf->srv, sf->pw, sf->ph, s_readback_resolve_rtv,
                        sf->w, sf->h,
                        sf->pw > sf->w || sf->ph > sf->h ? GPU_SCALE_BLIT_BOX
                                                         : GPU_SCALE_BLIT_BILINEAR)) {
        fprintf(stderr, "[GPU-SCALE] guest-sized readback resolve failed\n");
        return NULL;
    }
    return s_readback_resolve;
}

/* ---- debug surface probe (perf12) ----------------------------------------
 * RECOMP_DEBUG_PROBE=va[,va...] (hex) and RECOMP_DEBUG_PROBE_TRIGGER=<file>:
 * when the trigger file appears it is deleted and, for the next two frames,
 * each listed colour surface is copied out before any draw that follows a
 * write to it, and each listed address that is sampled as a texture without
 * a surface behind it is decoded once from guest memory. Raw BGRA8 (or
 * B5G6R5 for 16-bit surfaces) goes to RECOMP_DEBUG_PROBE_DIR as
 * probe_<gen>_<seq>_<S|T>_<va>_<w>x<h>_<bpp>.raw. Off unless set. */
static uint32_t s_probe_va[8];
static uint64_t s_probe_ws[8];
static int s_probe_tex_done[8];
static int s_probe_n = -1;
static unsigned s_probe_count;
static uint32_t s_probe_polled;

static void probe_init(void)
{
    const char *e = getenv("RECOMP_DEBUG_PROBE");
    s_probe_n = 0;
    while (e && *e && s_probe_n < 8) {
        char *end;
        unsigned long v = strtoul(e, &end, 16);
        if (end == e) break;
        s_probe_va[s_probe_n++] = (uint32_t)v;
        e = *end == ',' ? end + 1 : end;
    }
}

static void probe_write(const char *kind, uint32_t va, uint32_t seq, uint32_t w,
                        uint32_t h, uint32_t bpp, const void *data, size_t pitch)
{
    const char *dir = getenv("RECOMP_DEBUG_PROBE_DIR");
    char path[512];
    FILE *f;
    uint32_t y;
    snprintf(path, sizeof path, "%s\\probe_%u_%05u_%s_%08X_%ux%u_%u.raw",
             dir && *dir ? dir : ".", s_gen, seq, kind, va, w, h, bpp);
    f = fopen(path, "wb");
    if (!f) return;
    for (y = 0; y < h; ++y)
        fwrite((const uint8_t *)data + (size_t)y * pitch, 1, (size_t)w * bpp, f);
    fclose(f);
    s_probe_count++;
}

static void probe_dump_surf(Surf *sf, uint32_t seq)
{
    D3D11_TEXTURE2D_DESC td;
    D3D11_MAPPED_SUBRESOURCE m;
    VkrImage *st = NULL, *src;
    src = readback_source(sf);
    if (!src) return;
    memset(&td, 0, sizeof td);
    td.Width = sf->w;
    td.Height = sf->h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = surf_format(sf->bpp);
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &st))) return;
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)st, (ID3D11Resource *)src);
    if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)st, 0,
                                          D3D11_MAP_READ, 0, &m))) {
        probe_write("S", sf->va, seq, sf->w, sf->h, sf->bpp == 2 ? 2 : 4, m.pData,
                    m.RowPitch);
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)st, 0);
    }
    ID3D11Texture2D_Release(st);
}

static void probe_check(uint32_t seq, const Nv2aXBatch *xb)
{
    const char *trig;
    int i, st;
    if (s_probe_n < 0) probe_init();
    if (!s_probe_n) return;
    trig = getenv("RECOMP_DEBUG_PROBE_TRIGGER");
    if (!s_probe_armed && s_probe_polled != s_gen && trig && *trig &&
        GetFileAttributesA(trig) != INVALID_FILE_ATTRIBUTES) {
        DeleteFileA(trig);
        s_probe_armed = s_gen + 1;
        s_probe_count = 0;
        memset(s_probe_ws, 0, sizeof s_probe_ws);
        memset(s_probe_tex_done, 0, sizeof s_probe_tex_done);
        fprintf(stderr, "[PROBE] armed for frames %u-%u\n", s_probe_armed, s_probe_armed + 1);
    }
    s_probe_polled = s_gen;            /* the trigger file is polled once a frame */
    {   /* RECOMP_DEBUG_PROBE_ON_TEX=va or WxH: arm once, the first time a draw samples
         * that address (or a texture of that size); the texture joins the probe list. */
        static int on_tex_done;
        const char *ot = getenv("RECOMP_DEBUG_PROBE_ON_TEX");
        if (!s_probe_armed && !on_tex_done && ot && *ot && xb) {
            unsigned ww = 0, wh = 0;
            uint32_t want = 0;
            if (sscanf(ot, "%ux%u", &ww, &wh) != 2) { ww = wh = 0; want = (uint32_t)strtoul(ot, NULL, 16); }
            for (st = 0; st < 4; ++st)
                if (xb->tex_valid[st] && (ww ? xb->tex[st].width == ww && xb->tex[st].height == wh
                                             : xb->tex[st].offset == want)) {
                    want = xb->tex[st].offset;
                    if (s_probe_n < 8) s_probe_va[s_probe_n++] = want;
                    on_tex_done = 1;
                    s_probe_armed = s_gen + 1;
                    s_probe_count = 0;
                    memset(s_probe_ws, 0, sizeof s_probe_ws);
                    memset(s_probe_tex_done, 0, sizeof s_probe_tex_done);
                    {   /* also take a DEL capture of the same frames */
                        const char *sst = getenv("RECOMP_DEBUG_SCREENSHOT_TRIGGER");
                        FILE *tf = sst && *sst ? fopen(sst, "w") : NULL;
                        if (tf) fclose(tf);
                    }
                    fprintf(stderr, "[PROBE] armed by texture %08X for frames %u-%u\n",
                            want, s_probe_armed, s_probe_armed + 1);
                    break;
                }
        }
    }
    if (!s_probe_armed) return;
    if (s_gen > s_probe_armed + 1) {
        fprintf(stderr, "[PROBE] done: %u dumps\n", s_probe_count);
        if (s_zeq_draws)
            fprintf(stderr, "[ZEQ] frame %u: %u equal-depth draws, %u with near misses;"
                            " samples eq %llu, nearer %llu, farther-or-hidden %llu\n",
                    s_zeq_gen, s_zeq_draws, s_zeq_bad, (unsigned long long)s_zeq_tot[0],
                    (unsigned long long)s_zeq_tot[1], (unsigned long long)s_zeq_tot[2]);
        s_zeq_draws = s_zeq_bad = 0;
        memset(s_zeq_tot, 0, sizeof s_zeq_tot);
        s_probe_armed = 0;
        return;
    }
    if (xb && xb->state && s_gen >= s_probe_armed) {   /* log SET_CLIP_MIN/MAX changes */
        static float lmin = -1.0f, lmax = -1.0f;
        static uint32_t lzc = ~0u, lrt = ~0u;
        uint32_t zc = nv2a_backend_reg(0x1D78);   /* SET_ZMIN_MAX_CONTROL */
        uint32_t rt = s_cur ? s_cur->va : 0;
        if (xb->state->depth_min != lmin || xb->state->depth_max != lmax || zc != lzc || rt != lrt) {
            lmin = xb->state->depth_min; lmax = xb->state->depth_max; lzc = zc; lrt = rt;
            fprintf(stderr, "[PROBE] frame %u draw %u rt %08X: clip min %.1f max %.1f (zmax %.0f) zminmax_control %08X control0 %08X surface_format %08X\n",
                    s_gen, seq, rt, lmin, lmax, zeta_max(), zc, nv2a_backend_reg(0x0290),
                    nv2a_backend_reg(0x0208));
        }
    }
    {   /* RECOMP_DEBUG_PROBE_MAX: dump cap per window (default 240) */
        static unsigned probe_max;
        if (!probe_max) {
            const char *pm = getenv("RECOMP_DEBUG_PROBE_MAX");
            probe_max = pm && atoi(pm) > 0 ? (unsigned)atoi(pm) : 240u;
        }
        if (s_gen < s_probe_armed || s_probe_count >= probe_max) return;
    }
    if (xb && getenv("RECOMP_DEBUG_PROBE_ALLTEX")) {
        /* every distinct non-surface texture sampled in the window, once */
        static uint32_t seen[48];
        static unsigned nseen, seen_armed;
        if (seen_armed != s_probe_armed) { seen_armed = s_probe_armed; nseen = 0; }
        for (st = 0; st < 4; ++st) {
            const Nv2aTexture *t = &xb->tex[st];
            unsigned k;
            uint32_t *px;
            if (!xb->tex_valid[st] || nseen >= 48 || find_surf(t->offset) ||
                !t->width || !t->height || t->width * t->height > 2048u * 2048u)
                continue;
            for (k = 0; k < nseen && seen[k] != t->offset; ++k) ;
            if (k < nseen) continue;
            seen[nseen++] = t->offset;
            px = (uint32_t *)malloc((size_t)t->width * t->height * 4);
            if (px && nv2a_backend_decode_texture(t, px)) {
                char kind[16];
                snprintf(kind, sizeof kind, "T%02X", t->color);
                probe_write(kind, t->offset, seq, t->width, t->height, 4, px,
                            (size_t)t->width * 4);
            }
            free(px);
        }
    }
    if (xb && xb->state && getenv("RECOMP_DEBUG_PROBE_STATE")) {
        /* one line per draw in the probe window: what this draw (seq) is */
        const Nv2aRenderState *r = xb->state;
        char tx[4][48];
        for (st = 0; st < 4; ++st)
            if (xb->tex_valid[st])
                snprintf(tx[st], sizeof tx[st], "%08X:%02X:%ux%u:a%X", xb->tex[st].offset,
                         xb->tex[st].color, xb->tex[st].width, xb->tex[st].height,
                         nv2a_backend_reg(0x1B04 + 0x40u * (unsigned)st) & 0xFFFu);
            else
                snprintf(tx[st], sizeof tx[st], "-");
        fprintf(stderr, "[PROBESTATE] frame %u draw %u rt %08X blend %u %X/%X/%X depth %u %X w%u"
                        " prog %08X final %08X %08X t0 %s t1 %s t2 %s t3 %s\n",
                s_gen, seq, s_cur ? s_cur->va : 0, r->blend_enable, r->blend_src, r->blend_dst,
                r->blend_eq, r->depth_test_enable, r->depth_func, r->depth_write,
                nv2a_backend_reg(0x1E70), nv2a_backend_reg(0x0288), nv2a_backend_reg(0x028C),
                tx[0], tx[1], tx[2], tx[3]);
    }
    for (i = 0; i < s_probe_n; ++i) {
        Surf *sf = find_surf(s_probe_va[i]);
        if (sf && sf->wserial != s_probe_ws[i]) {
            s_probe_ws[i] = sf->wserial;
            probe_dump_surf(sf, seq);
        }
        if (!sf && xb && !s_probe_tex_done[i]) {
            for (st = 0; st < 4; ++st) {
                const Nv2aTexture *t = &xb->tex[st];
                uint32_t *px;
                if (!xb->tex_valid[st] || t->offset != s_probe_va[i] ||
                    !t->width || !t->height || t->width * t->height > 4096u * 4096u)
                    continue;
                px = (uint32_t *)malloc((size_t)t->width * t->height * 4);
                if (px && nv2a_backend_decode_texture(t, px)) {
                    char kind[16];
                    snprintf(kind, sizeof kind, "T%02X", t->color);
                    probe_write(kind, t->offset, seq, t->width, t->height, 4, px,
                                (size_t)t->width * 4);
                }
                free(px);
                s_probe_tex_done[i] = 1;
                break;
            }
        }
    }
}
static int apply_native_output(uint32_t width, uint32_t height, Surf *presented,
                               int require_shared)
{
    GpuScaleUpdate update;
    Surf colors[MAX_SURF];
    Depth depths[MAX_SURF];
    int replace_color[MAX_SURF] = {0}, replace_depth[MAX_SURF] = {0};
    SharedPresent shared = {0};
    ReadbackResolve resolve = {0};
    VkrImage *staging = NULL;
    Surf *readback = presented;
    int old_locked = 0, counting, recreated_depths = 0, i;

    if (!gpu_scale_prepare_output(width, height, &update))
        return 0;
    if (!update.changed)
        return 1;
    if (!s_dev) {
        fprintf(stderr, "[GPU-SCALE] output change requires an initialized D3D11 device;"
                        " retaining prior configuration\n");
        return 0;
    }
    memset(colors, 0, sizeof colors);
    memset(depths, 0, sizeof depths);
    counting = query_suspend_clear();
    if (require_shared &&
        !prepare_shared_present(width, height, &shared, &old_locked))
        goto failed;
    if (update.scale_changed) {
        for (i = 0; i < s_nsurf; ++i) {
            Surf *old = &s_surf[i];
            uint32_t pw, ph;
            if (!gpu_scale_surface_size_for(update.scale, old->w, old->h,
                                            old->aa_sx, old->aa_sy, &pw, &ph))
                goto failed;
            if (old->pw == pw && old->ph == ph)
                continue;
            colors[i] = *old;
            colors[i].pw = pw;
            colors[i].ph = ph;
            colors[i].scale_epoch = update.epoch;
            colors[i].tex = NULL;
            colors[i].rtv = NULL;
            colors[i].srv = NULL;
            if (!create_surf(&colors[i], old->srv, old->pw, old->ph))
                goto failed;
            replace_color[i] = 1;
            if (presented == old)
                readback = &colors[i];
        }
        for (i = 0; i < s_ndepth; ++i) {
            Depth *old = &s_depth[i], *next = &depths[i];
            uint32_t w, h;
            if (!depth_size_for(old, update.scale, &w, &h))
                goto failed;
            if (old->w == w && old->h == h)
                continue;
            next->va = old->va;
            next->w = w;
            next->h = h;
            next->pitch = old->pitch;
            next->format = old->format;
            next->surface_type = old->surface_type;
            next->recreated = 1;
            next->scale_epoch = update.epoch;
            memcpy(next->logical_w, old->logical_w, sizeof next->logical_w);
            memcpy(next->logical_h, old->logical_h, sizeof next->logical_h);
            if (!create_depth_resource(next, 1))
                goto failed;
            replace_depth[i] = 1;
        }
    }
    if (readback) {
        if ((readback->pw != readback->w || readback->ph != readback->h) &&
            (!s_readback_resolve || s_readback_resolve_w != readback->w ||
             s_readback_resolve_h != readback->h || s_readback_resolve_bpp != readback->bpp) &&
            !create_readback_resolve(readback, &resolve))
            goto failed;
        if ((!s_staging || s_staging_w != readback->w || s_staging_h != readback->h ||
             s_staging_bpp != readback->bpp) && !create_staging_texture(readback, &staging))
            goto failed;
    }
    if (!release_shared_resize_lock(&old_locked) || !gpu_scale_commit_output(&update))
        goto failed;
    for (i = 0; i < s_nsurf; ++i) {
        if (replace_color[i]) {
            release_surf(&s_surf[i]);
            s_surf[i] = colors[i];
        }
        s_surf[i].scale_epoch = update.epoch;
    }
    for (i = 0; i < s_ndepth; ++i) {
        if (replace_depth[i]) {
            release_depth(&s_depth[i]);
            s_depth[i] = depths[i];
            ++recreated_depths;
        }
        s_depth[i].scale_epoch = update.epoch;
    }
    if (shared.texture)
        install_shared_present(&shared);
    if (resolve.texture)
        install_readback_resolve(&resolve);
    if (staging)
        install_staging_texture(staging, presented);
    if (recreated_depths)
        fprintf(stderr, "[GPU-SCALE] %d resized depth/stencil surface(s) require guest"
                        " reinitialization; depth/stencil migration is not implemented\n",
                recreated_depths);
    if (s_cur)
        bind_targets(s_cur, s_cur_depth);
    else
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    query_resume_clear(counting);
    return 1;

failed:
    for (i = 0; i < s_nsurf; ++i)
        if (replace_color[i])
            release_surf(&colors[i]);
    for (i = 0; i < s_ndepth; ++i)
        if (replace_depth[i])
            release_depth(&depths[i]);
    if (staging) ID3D11Texture2D_Release(staging);
    release_readback_candidate(&resolve);
    release_shared_candidate(&shared);
    release_shared_resize_lock(&old_locked);
    if (s_cur)
        bind_targets(s_cur, s_cur_depth);
    else
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    query_resume_clear(counting);
    fprintf(stderr, "[GPU-SCALE] output picture %ux%u not committed;"
                    " retaining scale %.3f, epoch %u and prior resources\n",
            width, height, gpu_scale_value(), gpu_scale_epoch());
    return 0;
}

static void update_native_output(Surf *presented)
{
    uint32_t width, height;
    if (gpu_scale_native() && !gpu_scale_fixed_output(NULL, NULL) &&
        gpu_present_output_size(&width, &height))
        apply_native_output(width, height, presented,
                            s_direct_present && gpu_present_shared_ready(width, height));
}

#ifdef BRUTEFORCE_D3D11_TESTING
int bruteforce_d3d11_test_native_output(uint32_t width, uint32_t height,
                                        uint32_t color_va, int require_shared)
{
    Surf *presented = color_va ? find_surf(color_va) : NULL;
    if (color_va && !presented)
        return 0;
    return apply_native_output(width, height, presented, require_shared);
}
#endif

static struct {
    VkrImage *tex[2];
    uint32_t w, h, bpp, va, pitch;
    int cur, slot, pending;
    GuestSpanIdentity id;
    uint64_t wserial;
} s_arb;
static unsigned s_arb_async, s_arb_done, s_arb_dropped;
unsigned arb_stat(int i) { return i == 0 ? s_arb_async : i == 1 ? s_arb_done : s_arb_dropped; }

#ifdef RECOMP_DEBUG_TOOLS
/* Per-category tallies for one frame of the draw list. */
typedef struct { char key[64]; unsigned n; } DlTally;
static void dl_tally(DlTally *t, unsigned cap, unsigned *nt, const char *key)
{
    unsigned i;
    for (i = 0; i < *nt; i++)
        if (strcmp(t[i].key, key) == 0) { t[i].n++; return; }
    if (*nt < cap) {
        dl_copy(t[*nt].key, sizeof t[*nt].key, key, NULL);
        t[*nt].n = 1;
        (*nt)++;
    }
}

static void dl_tally_print(FILE *f, const char *title, DlTally *t, unsigned nt)
{
    unsigned i, j;
    for (i = 0; i < nt; i++)               /* small n: selection sort by count */
        for (j = i + 1; j < nt; j++)
            if (t[j].n > t[i].n) { DlTally x = t[i]; t[i] = t[j]; t[j] = x; }
    fprintf(f, "  %s:", title);
    for (i = 0; i < nt && i < 24; i++)
        fprintf(f, " %s=%u", t[i].key, t[i].n);
    if (nt > 24)
        fprintf(f, " (+%u more)", nt - 24);
    fprintf(f, "\n");
}

static const char *const s_texmode_name[19] = {
    "none", "2D", "3D", "cube", "pass", "clip", "bumpenv", "bumpenv_lum", "brdf",
    "dot_st", "dot_zw", "dot_rflct_diff", "dot_rflct_spec", "dot_str_3d",
    "dot_str_cube", "dep_ar", "dep_gb", "dot_product", "dot_rflct_spec_const"
};

static void dl_summary(FILE *f, int which)
{
    static DlTally outc[64], reason[128], soft[128], modes[64], blend[64], fog[32], rt[64];
    unsigned no = 0, nr = 0, ns = 0, nm = 0, nb = 0, nf = 0, nrt = 0, i;
    char key[96];
    const DlRec *r = s_dl[which];
    fprintf(f, "frame_draws gen %u: %u recorded, %u over the %u cap\n",
            s_dl_gen[which], s_dl_n[which], s_dl_drop[which], DL_CAP);
    for (i = 0; i < s_dl_n[which]; i++, r++) {
        int st;
        snprintf(key, sizeof key, "%c:%s", r->path, r->outcome[0] ? r->outcome : "unknown");
        dl_tally(outc, 64, &no, key);
        if (r->reason[0])
            dl_tally(reason, 128, &nr, r->reason);
        for (st = 0; st < 4; st++) {
            uint32_t m = (r->stage_program >> (st * 5)) & 0x1F;
            if (strncmp(r->tex_res[st], "soft:", 5) == 0 || strncmp(r->tex_res[st], "stale:", 6) == 0)
                dl_tally(soft, 128, &ns, r->tex_res[st]);
            if (m) {
                snprintf(key, sizeof key, "s%d:%s", st, m < 19 ? s_texmode_name[m] : "?");
                dl_tally(modes, 64, &nm, key);
            }
        }
        if (r->blend_en)
            snprintf(key, sizeof key, "%X/%X/%X", r->blend_src, r->blend_dst, r->blend_eq);
        else
            snprintf(key, sizeof key, "off");
        dl_tally(blend, 64, &nb, key);
        if (r->fog_en)
            snprintf(key, sizeof key, "mode%X_gen%X", r->fog_mode, r->fog_gen);
        else
            snprintf(key, sizeof key, "off");
        dl_tally(fog, 32, &nf, key);
        snprintf(key, sizeof key, "%08X_%ux%u", r->surf_va, r->surf_w, r->surf_h);
        dl_tally(rt, 64, &nrt, key);
    }
    dl_tally_print(f, "outcome", outc, no);
    dl_tally_print(f, "reasons", reason, nr);
    dl_tally_print(f, "texture_stage_fallbacks", soft, ns);
    dl_tally_print(f, "texture_modes", modes, nm);
    dl_tally_print(f, "blend(src/dst/eq)", blend, nb);
    dl_tally_print(f, "fog", fog, nf);
    dl_tally_print(f, "render_targets", rt, nrt);
}

static void dl_write_rows(FILE *f, int which)
{
    unsigned i;
    const DlRec *r = s_dl[which];
    for (i = 0; i < s_dl_n[which]; i++, r++) {
        int st;
        fprintf(f, "%u,%u,%c,%016llX,%u,%s,%s,%08X,%ux%u,%u,%08X,%08X,%08X,%08X,%08X,%03X,%08X,",
                r->gen, r->seq, r->path, (unsigned long long)r->vsh, r->count,
                r->outcome[0] ? r->outcome : "unknown", r->reason,
                r->surf_va, r->surf_w, r->surf_h, r->surf_bpp, r->zeta_va,
                r->stage_program, r->rc_control, r->final0, r->final1,
                r->dot_mapping & 0xFFF, r->other_input);
        for (st = 0; st < 4; st++) {
            uint32_t m = (r->stage_program >> (st * 5)) & 0x1F;
            if (r->tex_valid[st])
                fprintf(f, "%s,%08X,%ux%u,%02X,%u,%u,%s,", m < 19 ? s_texmode_name[m] : "?",
                        r->tex_va[st], r->tex_w[st], r->tex_h[st], r->tex_fmt[st],
                        r->tex_pitch[st], r->tex_cube[st], r->tex_res[st]);
            else
                fprintf(f, "%s,,,,,,%s,", m < 19 ? s_texmode_name[m] : "?", r->tex_res[st]);
        }
        fprintf(f, "%u,%X,%X,%X,%08X,%u,%X,%u,%u,%X,%u,%u,%X,%u,%X,%u,%u,%X,%X,%06X,%g,%g",
                r->blend_en, r->blend_src, r->blend_dst, r->blend_eq, r->color_mask,
                r->alpha_en, r->alpha_func, r->alpha_ref,
                r->depth_en, r->depth_func, r->depth_write, r->cull_en, r->cull_face,
                r->stencil_en, r->stencil_func, r->stencil_ref,
                r->fog_en, r->fog_mode, r->fog_gen, r->fog_color & 0xFFFFFF,
                (double)r->fog_p0, (double)r->fog_p1);
        /* perf12 extra columns */
        for (st = 0; st < 4; st++)
            fprintf(f, ",%02X,%08X,%u,%08X", r->tex_addr[st], r->tex_filter[st],
                    r->tex_border_src[st], r->tex_border[st]);
        fprintf(f, ",");
        if (r->has_rc) {
            unsigned n = r->rc.control & 0xF, i;
            if (n > 8) n = 8;
            for (i = 0; i < n; i++)
                fprintf(f, "%s%08X/%08X/%08X/%08X/%08X/%08X", i ? "|" : "",
                        r->rc.color_icw[i], r->rc.alpha_icw[i], r->rc.color_ocw[i],
                        r->rc.alpha_ocw[i], r->rc.factor0[i], r->rc.factor1[i]);
            fprintf(f, ",%08X,%08X", r->rc.final_c0, r->rc.final_c1);
        } else {
            fprintf(f, ",,");
        }
        fprintf(f, ",%X,%g,%g", r->poff_en, (double)r->poff_scale, (double)r->poff_bias);
        if (r->has_zeq)
            fprintf(f, ",%llu,%llu,%llu", (unsigned long long)r->zeq_eq,
                    (unsigned long long)r->zeq_le, (unsigned long long)r->zeq_ge);
        else
            fprintf(f, ",,,");
        fprintf(f, "\n");
    }
}

/* DEL: settings, per-category counters for the last two frames into the
 * sidecar, and the full draw list to <png>.draws.csv. */
void halo2_debug_drawlist_write(const char *png_path, FILE *sidecar)
{
    char path[1024];
    size_t len;
    const char *dot;
    FILE *f;
    const Halo2Settings *hs = halo2_settings_get();
    int prev = s_dl_cur ^ 1;

    if (sidecar) {
        if (hs)
            fprintf(sidecar, "settings: scale=%dx fullscreen=%d vsync=%d aniso=%d aa=%d"
                             " (live: scale=%.2fx msaa=%u aniso=%d mips=%d)\n",
                    hs->resolution_scale, hs->fullscreen, hs->vsync, hs->anisotropy, hs->aa,
                    gpu_scale_value(), (unsigned)s_msaa_want, s_tex_aniso, s_tex_mips);
        fprintf(sidecar, "last_apply: %s\n", halo2_settings_last_apply()
                ? halo2_settings_last_apply() : "(none)");
        if (s_dl[0]) {
            fprintf(sidecar, "frame_draw_summary (previous frame, then the frame being built):\n");
            dl_summary(sidecar, prev);
            dl_summary(sidecar, s_dl_cur);
        } else {
            fprintf(sidecar, "frame_draw_summary: (no draws recorded yet)\n");
        }
    }
    if (!s_dl[0] || !png_path)
        return;
    len = strlen(png_path);
    if (len + 16 >= sizeof path)
        return;
    memcpy(path, png_path, len + 1);
    dot = strrchr(path, '.');
    if (!dot)
        return;
    memcpy((char *)dot, ".draws.csv", 11);
    f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "[SCREENSHOT] could not write draw list %s\n", path);
        return;
    }
    fprintf(f, "# Halo 2 debug draw list (RECOMP_DEBUG_TOOLS): previous frame gen %u (%u draws,"
               " %u over cap) then current frame gen %u (%u draws, %u over cap)\n",
            s_dl_gen[prev], s_dl_n[prev], s_dl_drop[prev],
            s_dl_gen[s_dl_cur], s_dl_n[s_dl_cur], s_dl_drop[s_dl_cur]);
    fprintf(f, "# path V=vertex program on GPU, X=CPU-transformed batch, F=vertex program fell back"
               " to CPU. tex result: ok, stale:<why> (last-good view), soft:<why> (stage reads 0)."
               " NV2A enums: blend GL factors, compare 0x200+func, fog mode 0x2601 linear"
               " 0x800 exp 0x801 exp2.\n");
    fprintf(f, "gen,seq,path,vsh,count,outcome,reason,rt_va,rt_size,rt_bpp,zeta_va,stage_program,"
               "rc_control,final0,final1,dot_mapping,other_input");
    {
        int st;
        for (st = 0; st < 4; st++)
            fprintf(f, ",t%d_mode,t%d_va,t%d_size,t%d_fmt,t%d_pitch,t%d_cube,t%d_result",
                    st, st, st, st, st, st, st);
    }
    fprintf(f, ",blend_en,blend_src,blend_dst,blend_eq,color_mask,alpha_en,alpha_func,alpha_ref,"
               "depth_en,depth_func,depth_write,cull_en,cull_face,stencil_en,stencil_func,"
               "stencil_ref,fog_en,fog_mode,fog_gen,fog_color,fog_p0,fog_p1");
    {
        int st;
        for (st = 0; st < 4; st++)
            fprintf(f, ",t%d_addr,t%d_filter,t%d_border_src,t%d_border", st, st, st, st);
    }
    fprintf(f, ",rc_stages(cicw/aicw/cocw/aocw/f0/f1),final_c0,final_c1,poff_en(fill|line<<1|point<<2),poff_scale,poff_bias,zeq_eq,zeq_nearer,zeq_farther\n");
    dl_write_rows(f, prev);
    dl_write_rows(f, s_dl_cur);
    fclose(f);
    fprintf(stderr, "[SCREENSHOT] draw list %s\n", path);
}
#endif /* RECOMP_DEBUG_TOOLS */

#ifdef RECOMP_DEBUG_TOOLS
void halo2_debug_sidecar_gpu(FILE *f)

{
    extern unsigned s_relayout_rb_n(void), s_relayout_rb_fail_n(void);
    extern unsigned arb_stat(int);
    unsigned i, start, count;
    const Surf *presented = s_last_presented ? s_last_presented : s_cur;

    fprintf(f, "frame_gen: %u\n", s_gen);
    fprintf(f, "flips_lifetime: %u\n", s_flip_life);
    fprintf(f, "flips_in_stats_window: %u\n", s_st.flips);
    fprintf(f, "present: %ux%u (shared handle %s)\n",
            s_present_w, s_present_h, s_present_shared ? "yes" : "no");
    if (presented)
        fprintf(f, "guest_surface: va=0x%08X %ux%u physical %ux%u bpp=%u pitch=%u dirty=%d\n",
                presented->va, presented->w, presented->h, presented->pw, presented->ph,
                presented->bpp, presented->pitch, presented->gpu_dirty);
    else
        fprintf(f, "guest_surface: (none)\n");
    {
        IDXGIDevice *dxgi_device = NULL;
        IDXGIAdapter *adapter = NULL;
        DXGI_ADAPTER_DESC desc;
        LARGE_INTEGER driver_version;
        char adapter_name[512];
        char driver[64];
        HRESULT hr;
        unsigned feature = 0;
        adapter_name[0] = 0;
        driver[0] = 0;
        if (s_dev && SUCCEEDED(ID3D11Device_QueryInterface(s_dev, &IID_IDXGIDevice, (void **)&dxgi_device))
            && dxgi_device) {
            if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi_device, &adapter)) && adapter) {
                if (SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &desc))) {
                    if (!WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1,
                                             adapter_name, sizeof adapter_name, NULL, NULL))
                        snprintf(adapter_name, sizeof adapter_name, "(unreadable)");
                    /* Same query report_device_identity uses; may return
                     * DXGI_ERROR_UNSUPPORTED (0x887A0004) on some drivers. */
                    hr = IDXGIAdapter_CheckInterfaceSupport(adapter, &IID_ID3D11Device, &driver_version);
                    if (SUCCEEDED(hr))
                        snprintf(driver, sizeof driver, "%u.%u.%u.%u",
                                 HIWORD(driver_version.HighPart), LOWORD(driver_version.HighPart),
                                 HIWORD(driver_version.LowPart), LOWORD(driver_version.LowPart));
                    else
                        snprintf(driver, sizeof driver, "unavailable:0x%08lX", (unsigned long)hr);
                    fprintf(f, "adapter: %s\n", adapter_name);
                    fprintf(f, "adapter_id: vendor=0x%04X device=0x%04X\n",
                            desc.VendorId, desc.DeviceId);
                    fprintf(f, "adapter_driver: %s\n", driver);
                    fprintf(f, "adapter_vram_bytes: %llu\n",
                            (unsigned long long)desc.DedicatedVideoMemory);
                }
                IDXGIAdapter_Release(adapter);
            } else {
                fprintf(f, "adapter: (GetAdapter failed)\n");
            }
            IDXGIDevice_Release(dxgi_device);
        } else {
            fprintf(f, "adapter: (no device)\n");
        }
        feature = (unsigned)ID3D11Device_GetFeatureLevel(s_dev);
        fprintf(f, "feature_level: 0x%04X\n", feature);
    }

    fprintf(f, "stats_window:\n");
    fprintf(f, "  draws: %u (extended %u, vsh %u raw %u cpu_fallback %u) triangles %u\n",
            s_st.draws, s_st.xdraws, s_st.vdraws, s_st.vraw, s_st.vfall, s_st.tris);
    fprintf(f, "  clears %u uploads %u rtt %u overlap_rtt %u ps_compiles %u\n",
            s_st.clears, s_st.uploads, s_st.rtt, s_st.overlap_rtt, s_st.ps_compiles);
    fprintf(f, "  declined_batches: no_color_surface=%u begin=%u guest_sync_clip=%u"
              " texture=%u (cpu_skipped=%u) combiner_shader=%u\n",
            s_xrej[0], s_xrej[1], s_xrej[2], s_xrej[3], s_texrej_skips, s_xrej[4]);
    fprintf(f, "  alias_rejects: allocation_gone=%u alias_uncertain=%u sync_failed=%u"
              " dirty_non_exact=%u dirty_beside_exact=%u strict_bounds=%u no_view=%u\n",
            s_arej[0], s_arej[1], s_arej[2], s_arej[3], s_arej[4], s_arej[5], s_arej[6]);
    fprintf(f, "  tex_unsupported: %u (cached hits %u) stale_fallback=%u soft=%u stale_surface=%u\n",
            s_st.tex_unsupported, s_st.tex_unsupported_hits,
            s_st.tex_stale_fallback, s_st.tex_soft, s_st.tex_stale_surface);
    fprintf(f, "  textures: gpu=%u cpu=%u bc=%u direct=%u stale_pitch=%u\n",
            s_st.tex_gpu, s_st.tex_cpu, s_st.tex_bc, s_st.tex_direct, s_st.tex_pitch);
    fprintf(f, "  depth: seeds=%u samples=%u snapshots=%u rejected=%u"
              " stencil_aliases=%u conversions=%u\n",
            s_st.depth_seeds, s_st.depth_samples, s_st.depth_snapshots, s_st.depth_rejected,
            s_st.stencil_samples, s_st.stencil_conversions);
    fprintf(f, "  guest_uploads=%u guest_conflicts=%u shared_presents=%u present_busy=%u\n",
            s_st.guest_uploads, s_st.guest_conflicts, s_st.present_shared, s_st.present_busy);
    fprintf(f, "  readbacks=%u coherent=%u work_batches=%u waits=%u relayout_rb=%u fail=%u"
              " write_order_wins=%u delayed_rb=%u done=%u dropped=%u msaa_resolve=%u\n",
            s_st.readbacks, s_st.readback_coherent, s_st.work_batches, s_st.work_waits,
            s_relayout_rb_n(), s_relayout_rb_fail_n(), s_order_wins,
            arb_stat(0), arb_stat(1), arb_stat(2), s_st.msaa_resolve_samples);
    fprintf(f, "recent_events (alias/unsupported/rejects, newest last, cap %u):\n", DEBUG_NOTE_MAX);
    count = s_dbg_note_n;
    start = count ? (s_dbg_note_i - count) % DEBUG_NOTE_MAX : 0;
    if (!count)
        fprintf(f, "  (none recorded)\n");
    for (i = 0; i < count; i++) {
        const DebugNote *n = &s_dbg_notes[(start + i) % DEBUG_NOTE_MAX];
        {
            const char *cls = n->soft ? "soft" : "hard";
            int st;
            if (n->kind[0] == 's' && n->kind[1] == 't' && n->kind[2] == 'a')
                cls = "stale";
            fprintf(f, "  frame %u %s %s va=0x%08X %ux%u fmt=0x%02X extra=%u %s"
                       " vsh=0x%016llX idx=%u stages=",
                    n->frame, cls, n->kind, n->va, n->w, n->h, n->fmt, n->extra, n->detail,
                    (unsigned long long)n->vsh, n->indices);
            for (st = 0; st < 4; st++)
                fprintf(f, " [%d:va=0x%08X %ux%u fmt=0x%02X mode=%u]",
                        st, n->stage_va[st], n->stage_w[st], n->stage_h[st],
                        n->stage_fmt[st], n->stage_mode[st]);
            fprintf(f, " block=va=0x%08X %ux%u pitch=%u bpp=%u wserial=%llu age=%u",
                    n->block_va, n->block_w, n->block_h, n->block_pitch, n->block_bpp,
                    (unsigned long long)n->block_wserial, n->block_age);
            fprintf(f, "\n");
        }
    }
}
#endif


static int async_rb_enabled(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_GPU_ASYNC_READBACK");
        on = e && e[0] == '1';   /* opt-in: guest memory lags the presented frame by one flip */
        if (on && s_direct_present)
            fprintf(stderr, "[GPU-D3D11] delayed flip readback enabled (shared-present flips;"
                            " guest framebuffer lags one flip)\n");
    }
    return on && !rpz_ab_off(256);
}

static int arb_ensure(const Surf *sf)
{
    int i;
    if (s_arb.tex[0] && s_arb.w == sf->w && s_arb.h == sf->h && s_arb.bpp == sf->bpp)
        return 1;
    if (s_arb.pending)
        return 0;
    for (i = 0; i < 2; ++i) {
        if (s_arb.tex[i]) ID3D11Texture2D_Release(s_arb.tex[i]);
        s_arb.tex[i] = NULL;
    }
    for (i = 0; i < 2; ++i) {
        D3D11_TEXTURE2D_DESC td;
        memset(&td, 0, sizeof td);
        td.Width = sf->w;
        td.Height = sf->h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = surf_format(sf->bpp);
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_arb.tex[i]))) {
            s_arb.tex[i] = NULL;
            return 0;
        }
    }
    s_arb.w = sf->w;
    s_arb.h = sf->h;
    s_arb.bpp = sf->bpp;
    return 1;
}

/* Write the pending frame into guest memory (it finished on the GPU a frame ago). */
static void arb_complete(void)
{
    D3D11_MAPPED_SUBRESOURCE m;
    Surf *sf;
    HRESULT hr;
    size_t row;
    uint32_t y;

    if (!s_arb.pending)
        return;
    s_arb.pending = 0;
    sf = find_surf(s_arb.va);
    if (!sf || sf->w != s_arb.w || sf->h != s_arb.h || sf->bpp != s_arb.bpp ||
        sf->pitch != s_arb.pitch || !same_guest_identity(&sf->identity, &s_arb.id) ||
        !ensure_guest_shadow(sf)) {
        s_arb_dropped++;
        return;
    }
    hr = ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_arb.tex[s_arb.slot], 0,
                                D3D11_MAP_READ, 0, &m);
    gpu_d3d11_check_device(s_dev, hr, "mapping delayed readback");
    if (FAILED(hr)) {
        s_arb_dropped++;
        return;
    }
    row = surf_guest_row(sf);
    if (checked_write_guest_surface(sf, m.pData, m.RowPitch)) {
        for (y = 0; y < sf->h; ++y)
            memcpy(sf->guest_shadow + (size_t)y * row,
                   (const uint8_t *)m.pData + (size_t)y * m.RowPitch, row);
        sf->guest_check_gen = s_gen;
        sf->guest_exact = 0;
        if (sf->wserial == s_arb.wserial) {   /* not drawn since the copy */
            sf->gpu_dirty = 0;
            sf->alias_uncertain = 0;
        }
        s_arb_done++;
        if (arbdbg())
            fprintf(stderr, "[ARBDBG]   wrote %08X guest now %08X\n", sf->va, arbdbg_sum(sf->va, sf->pitch, sf->h));
    } else {
        sf->guest_check_gen = 0;
        s_arb_dropped++;
    }
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_arb.tex[s_arb.slot], 0);
}

static unsigned s_arbdbg_n;
static int arbdbg(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("RECOMP_ARB_DEBUG"); on = e && e[0] == '1'; }
    return on && (s_arbdbg_n % 1500) < 10;
}
static uint32_t arbdbg_sum(uint32_t va, uint32_t pitch, uint32_t h)
{
    const uint32_t *p = (const uint32_t *)GUEST(va + pitch * (h / 2));
    uint32_t i, x = 0;
    for (i = 0; i < 64; ++i) x = x * 31 + p[i * 2];
    return x;
}
/* Put a colour surface's pixels in guest memory. present: it is the frame the
 * title flipped, so it also goes to the screen (the shared GPU frame), is the
 * last presented surface, and may be read back asynchronously. Every other
 * readback (a small render target the title samples as a texture) only copies:
 * presenting it showed a cutscene's 320x240 blur target on every other frame,
 * stretched past the letterbox (Arbiter intro on a GTX 1650, 2026-11-24). */
static int d3d_readback_ex(uint32_t color_va, int present)
{
    Surf *sf = find_surf(color_va);
    VkrImage *source;
    D3D11_MAPPED_SUBRESOURCE m;
    GuestSpanIdentity identity;
    uint32_t y, row;
    double t0 = qpc_ms();
    HRESULT hr;
    int ok = 0, counting, exact, matches = 1, fast = 0;

    if (s_dev)
        gpu_d3d11_check_device(s_dev, S_OK, "starting surface readback");
    if (!sf || !s_dev)
        return 0;
    gpu_work_begin();
    if (present) {
        s_last_presented = sf;
        update_native_output(sf);
    }
    counting = query_suspend_clear();
    if (!sync_guest_surface(sf, 1))
        goto done;
    if (present)
        publish_shared_present(sf);
    else
        s_shared_ok = 0;                            /* no async readback: the title reads it now */
#ifdef H2_BUGCAPTURE
    if (present)
        capstats_frame();
    if (present)
        h2cap_frame();                              /* Delete: the player bug capture's steps, once a flip */
#endif
#ifdef RECOMP_DEBUG_TOOLS
    if (present && halo2_screenshot_enabled()) {
        if (!s_shared_ok)
            halo2_screenshot_try_copy(s_dev, s_ctx, sf->tex, sf->pw, sf->ph, surf_format(sf->bpp));
        halo2_screenshot_finalize(s_ctx);
    }
#endif
    s_arbdbg_n++;
    if (arbdbg())
        fprintf(stderr, "[ARBDBG] #%u gen %u rb va %08X %ux%u p%u bpp%u pw%u ph%u shared %d pend %d pva %08X dirty %d guest %08X\n",
                s_arbdbg_n, (unsigned)s_gen, color_va, sf->w, sf->h, sf->pitch, sf->bpp, sf->pw, sf->ph,
                s_shared_ok, s_arb.pending, s_arb.va, sf->gpu_dirty, arbdbg_sum(sf->va, sf->pitch, sf->h));
    if (s_shared_ok && async_rb_enabled() && (sf->bpp == 4 || sf->bpp == 2)) {
        VkrImage *src;
        arb_complete();
        src = readback_source(sf);
        if (src && arb_ensure(sf)) {
            int slot = s_arb.cur;
            s_arb.cur ^= 1;
            ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_arb.tex[slot],
                                             (ID3D11Resource *)src);
            s_arb.slot = slot;
            s_arb.pending = 1;
            s_arb.va = sf->va;
            s_arb.pitch = sf->pitch;
            s_arb.id = sf->identity;
            s_arb.wserial = sf->wserial;
            sf->guest_exact = 0;
            s_arb_async++;
            s_st.readbacks++;
            s_st.readback_ms += qpc_ms() - t0;
            ok = 1;
            goto done;
        }
    }
    arb_complete();
    if (s_skip_clean_readback && !gpu_scale_requested() && sf->guest_exact && !sf->gpu_dirty &&
        !getenv("RECOMP_FRAME_STATS") && !getenv("RECOMP_FB_DUMP") &&
        !getenv("RECOMP_FB_DUMP_FLIPS") && !getenv("RECOMP_PRESENTER_CAPTURE")) {
        gpu_work_finish();
#ifdef BRUTEFORCE_D3D11_TESTING
        if (scale_test_failure("guest-change-wait"))
            *(uint32_t *)GUEST(sf->va) ^= 1u;
#endif
        if (!guest_surface_changed(sf)) {
            s_st.readback_coherent++;
            s_st.readback_ms += qpc_ms() - t0;
            ok = 1;
            goto done;
        }
        sf->guest_exact = 0;
    }
    source = readback_source(sf);
    if (!source)
        goto done;
    if (!s_staging || s_staging_w != sf->w || s_staging_h != sf->h || s_staging_bpp != sf->bpp) {
        VkrImage *candidate;
        if (!create_staging_texture(sf, &candidate))
            goto done;
        install_staging_texture(candidate, sf);
    }
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_staging,
                                     (ID3D11Resource *)source);
    {
        RPZ_BEGIN(rpz_map);
        hr = ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_staging, 0,
                                    D3D11_MAP_READ, 0, &m);
        RPZ_END(RPZ_GPU_WAIT, rpz_map);
    }
    if (scale_test_failure("readback-loss"))
        hr = DXGI_ERROR_DEVICE_REMOVED;
    gpu_d3d11_check_device(s_dev, hr, "mapping surface readback");
    if (FAILED(hr)) {
        fprintf(stderr, "[GPU-D3D11] readback map failed 0x%08lX\n", (unsigned long)hr);
        goto done;
    }
    row = sf->w * sf->bpp;
    if (row > sf->pitch)
        row = sf->pitch;
    if (!checked_write_guest_surface(sf, m.pData, m.RowPitch)) {
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_staging, 0);
        sf->guest_check_gen = 0;
        sf->gpu_dirty = 1;
        sf->guest_exact = 0;
        sf->alias_uncertain = 1;
        goto done;
    }
#ifdef BRUTEFORCE_D3D11_TESTING
    if (scale_test_failure("guest-change-readback"))
        *(uint32_t *)GUEST(sf->va) ^= 1u;
    if (scale_test_failure("guest-guard-readback")) {
        DWORD old_protection;
        VirtualProtect(GUEST(sf->va), 1, PAGE_READWRITE | PAGE_GUARD, &old_protection);
    }
#endif
    fast = surf_fast_enabled();
    if (fast ? !surf_identity_current(sf)
             : (!copy_guest_surface(sf, &identity) || !same_guest_identity(&sf->identity, &identity))) {
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_staging, 0);
        sf->guest_check_gen = 0;
        sf->gpu_dirty = 1;
        sf->guest_exact = 0;
        sf->alias_uncertain = 1;
        goto done;
    }
    for (y = 0; y < sf->h; y++) {
        const uint8_t *gpu_row = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
        if (!fast && memcmp(s_surface_probe + (size_t)y * sf->pitch, gpu_row, row))
            matches = 0;
        memcpy(sf->guest_shadow + (size_t)y * row, gpu_row, row);
    }
    exact = matches && s_skip_clean_readback && sf->bpp == 4 && sf->pitch >= sf->w * 4 &&
            sf->pw == sf->w && sf->ph == sf->h;
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_staging, 0);
    sf->guest_check_gen = matches ? s_gen : 0;
    sf->gpu_dirty = !matches;
    sf->guest_exact = exact;
    sf->alias_uncertain = !matches;
    s_st.readbacks++;
    s_st.readback_ms += qpc_ms() - t0;
    gpu_d3d11_check_device(s_dev, S_OK, "completing surface readback");
    if (!matches) {
        static unsigned rejected;
        if (rejected < 16) {
            ++rejected;
            fprintf(stderr, "[GPU-D3D11] guest color surface %08X changed during readback%s\n",
                    sf->va, rejected == 16 ? " (further reports suppressed)" : "");
        }
        goto done;
    }
    ok = 1;
done:
    if (s_cur)
        bind_targets(s_cur, s_cur_depth);
    query_resume_clear(counting);
    return ok;
}

static int d3d_flip_readback(uint32_t color_va)
{
    if (rtlog_on()) {
        fprintf(stderr, "[RTLOG] g%u flip readback %08X\n", s_gen, color_va);
        rtdump_surface(find_surf(color_va), "flip");
    }
    int tracked = find_surf(color_va) != NULL;
    int ok = d3d_readback_ex(color_va, 1);
    rla_complete();         /* queued relayout bytes: the GPU is past them by now */
    if (tracked && !ok) {
        fprintf(stderr, "[GPU-D3D11] cannot make tracked color surface %08X guest-visible;"
                        " stopping before presentation, dumps or frame statistics\n", color_va);
        fflush(stderr);
        abort();
    }
    return ok;
}

#ifdef BRUTEFORCE_D3D11_TESTING
int bruteforce_d3d11_test_snapshot(uint32_t color_va, uint32_t depth_va,
                                   BruteforceD3D11TestSnapshot *snapshot)
{
    Surf *color = find_surf(color_va);
    Depth *depth = NULL;
    int i;
    if (!snapshot || !color)
        return 0;
    for (i = 0; i < s_ndepth; ++i)
        if (s_depth[i].va == depth_va) { depth = &s_depth[i]; break; }
    if (depth_va && !depth)
        return 0;
    memset(snapshot, 0, sizeof *snapshot);
    snapshot->color = (uintptr_t)color->tex;
    snapshot->color_rtv = (uintptr_t)color->rtv;
    snapshot->color_srv = (uintptr_t)color->srv;
    snapshot->color_width = color->pw;
    snapshot->color_height = color->ph;
    if (depth) {
        snapshot->depth = (uintptr_t)depth->tex;
        snapshot->depth_dsv = (uintptr_t)depth->dsv;
        snapshot->depth_width = depth->w;
        snapshot->depth_height = depth->h;
    }
    snapshot->shared = (uintptr_t)s_present_shared;
    snapshot->shared_rtv = (uintptr_t)s_present_rtv;
    snapshot->shared_mutex = (uintptr_t)s_present_mutex;
    snapshot->shared_width = s_present_w;
    snapshot->shared_height = s_present_h;
    snapshot->resolve = (uintptr_t)s_readback_resolve;
    snapshot->resolve_rtv = (uintptr_t)s_readback_resolve_rtv;
    snapshot->resolve_width = s_readback_resolve_w;
    snapshot->resolve_height = s_readback_resolve_h;
    snapshot->staging = (uintptr_t)s_staging;
    snapshot->bound_color = (uintptr_t)(s_cur ? s_cur->tex : NULL);
    snapshot->bound_depth = (uintptr_t)(s_cur_depth ? s_cur_depth->tex : NULL);
    snapshot->scale = gpu_scale_value();
    snapshot->epoch = gpu_scale_epoch();
    return 1;
}

int bruteforce_d3d11_test_shared_busy(int busy)
{
    HRESULT hr;
    if (!s_present_mutex)
        return 0;
    hr = IDXGIKeyedMutex_AcquireSync(s_present_mutex, busy ? 0 : 1, 0);
    if (hr == S_OK)
        hr = IDXGIKeyedMutex_ReleaseSync(s_present_mutex, busy ? 1 : 0);
    return hr == S_OK;
}

int bruteforce_d3d11_test_readback(uint32_t color_va)
{
    return d3d_readback_ex(color_va, 1);
}

int bruteforce_d3d11_test_pipeline(uint32_t color_va, uint32_t depth_va,
                                    BruteforceD3D11PipelineStats *stats)
{
    Surf *color = color_va ? find_surf(color_va) : NULL;
    Depth *depth = NULL;
    int i;
    if (!stats || (color_va && !color))
        return 0;
    for (i = 0; i < s_ndepth; ++i)
        if (s_depth[i].va == depth_va) { depth = &s_depth[i]; break; }
    if (depth_va && !depth)
        return 0;
    memset(stats, 0, sizeof *stats);
    stats->readbacks = s_st.readbacks;
    stats->coherent = s_st.readback_coherent;
    stats->work_submitted = s_work_submitted;
    stats->work_waits = s_work_wait_count;
    stats->work_queued = s_work_count;
    stats->work_peak = s_work_peak;
    stats->work_operations = s_work_operations;
    stats->injected_pending = s_work_test_pending_seen;
    if (color) {
        stats->gpu_dirty = color->gpu_dirty;
        stats->guest_exact = color->guest_exact;
    }
    if (depth) {
        stats->depth_revision = depth->revision;
        stats->packed_revision = depth->packed_revision;
        stats->packed_valid = depth->packed_valid;
        stats->depth_gpu_dirty = depth->gpu_dirty;
        stats->depth_conflict = depth->guest_conflict;
        stats->depth_initialized = depth->initialized;
        stats->stencil_conversions = s_st.stencil_conversions;
    }
    return 1;
}

void bruteforce_d3d11_test_pending_work(unsigned polls)
{
    s_work_test_pending = polls;
}

void bruteforce_d3d11_test_finish_work(void)
{
    gpu_work_finish();
}
#endif

/* Debug: a RenderDoc capture of one guest frame. The rendering process never presents, so RenderDoc's own capture
 * key has no frame to take there; when RenderDoc is injected (renderdoccmd --opt-hook-children) and
 * data\rdoc.trigger appears, the frame between two flips is captured through RenderDoc's in-app API. */
#ifndef H2_RELEASE   /* never in a player build */
#include "renderdoc_app.h"
static void rdoc_frame_hook(void)
{
    static RENDERDOC_API_1_1_2 *api;
    static int tried, capturing;
    static unsigned poll;
    if (!capturing && (poll++ % 30u) != 0)
        return;
    if (!tried) {
        HMODULE m = GetModuleHandleA("renderdoc.dll");
        tried = 1;
        if (m) {
            pRENDERDOC_GetAPI get = (pRENDERDOC_GetAPI)(void *)GetProcAddress(m, "RENDERDOC_GetAPI");
            if (!get || !get(eRENDERDOC_API_Version_1_1_2, (void **)&api))
                api = NULL;
        }
        fprintf(stderr, "[RDOC] in-app API %s\n", api ? "ready (data\\rdoc.trigger captures a frame)" : "absent");
    }
    if (!api || !s_dev)
        return;
    if (capturing) {
        capturing = 0;
        fprintf(stderr, "[RDOC] frame g%u captured: %u\n", s_gen, (unsigned)api->EndFrameCapture(s_dev, NULL));
        return;
    }
    if (GetFileAttributesA("data\\rdoc.trigger") != INVALID_FILE_ATTRIBUTES) {
        DeleteFileA("data\\rdoc.trigger");
        api->StartFrameCapture(s_dev, NULL);
        capturing = 1;
    }
}

#else
#define rdoc_frame_hook() ((void)0)
#endif
static void d3d_flip(void)
{
    rdoc_frame_hook();
    s_pipe.valid = 0;
    pump_live_settings();
    if (s_dev) {
        gpu_d3d11_check_device(s_dev, S_OK, "completing flip");
        gpu_work_begin();
    }
    update_native_output(s_last_presented ? s_last_presented : s_cur);
    if (s_dev)
        gpu_work_checkpoint();
#ifdef RECOMP_DEBUG_TOOLS
    dl_flip();
#endif
    s_gen++;
    stats_flip();
}

#ifdef BRUTEFORCE_D3D11_TESTING
void bruteforce_d3d11_test_flip(void) { d3d_flip(); }
ID3D11Device *bruteforce_d3d11_test_device(void) { return s_dev; }
ID3D11DeviceContext *bruteforce_d3d11_test_context(void) { return s_ctx; }
int bruteforce_d3d11_test_texture_index(void)
{
    Nv2aTexture first = {0}, second, candidate, cube, replacement;
    uint32_t *seen = NULL;
    uint32_t first_offset = 0, second_offset = 0;
    unsigned bucket, i, probes;
    int saved_mips = s_tex_mips;
    int saved_index_enabled = s_tex_index_enabled;
    int ok = 0;
    Tex *entry;

#define INDEX_CHECK(condition, message) do { \
    if (!(condition)) { fprintf(stderr, "FAIL: %s\n", message); goto done; } \
} while (0)

    INDEX_CHECK(s_tex && s_ntex == 0, "texture index starts empty");
    s_tex_index_enabled = 1;
    seen = (uint32_t *)malloc(sizeof *seen * TEX_INDEX_BUCKETS);
    INDEX_CHECK(seen != NULL, "allocate texture index collision table");
    for (i = 0; i < TEX_INDEX_BUCKETS; ++i)
        seen[i] = UINT32_MAX;

    first.width = first.height = 4;
    first.pitch = 16;
    first.color = 0x12;
    first.levels = 1;
    for (i = 0; i <= TEX_INDEX_BUCKETS; ++i) {
        candidate = first;
        candidate.offset = 0x01000000u + i * 0x80u;
        bucket = tex_key_bucket(&candidate, 0, 0, 1);
        if (seen[bucket] != UINT32_MAX) {
            first_offset = seen[bucket];
            second_offset = candidate.offset;
            break;
        }
        seen[bucket] = candidate.offset;
    }
    INDEX_CHECK(first_offset && second_offset, "find texture descriptor collision");
    first.offset = first_offset;
    second = first;
    second.offset = second_offset;

    entry = tex_slot(NULL);
    memset(entry, 0, sizeof *entry);
    set_tex_key(entry, &first, 0, 0, 1);
    entry->last_use = 1;
    entry = tex_slot(NULL);
    memset(entry, 0, sizeof *entry);
    set_tex_key(entry, &second, 0, 0, 1);
    entry->last_use = 2;

    probes = 0;
    INDEX_CHECK(tex_index_find(&first, 0, 0, 1, &probes) == &s_tex[0] && probes == 2,
                "collision chain finds first descriptor");
    probes = 0;
    INDEX_CHECK(tex_index_find(&second, 0, 0, 1, &probes) == &s_tex[1] && probes == 1,
                "collision chain finds second descriptor");
    candidate = first; candidate.width++;
    INDEX_CHECK(!tex_index_find(&candidate, 0, 0, 1, NULL), "width is indexed");
    candidate = first; candidate.height++;
    INDEX_CHECK(!tex_index_find(&candidate, 0, 0, 1, NULL), "height is indexed");
    candidate = first; candidate.pitch += 4;
    INDEX_CHECK(!tex_index_find(&candidate, 0, 0, 1, NULL), "pitch is indexed");
    candidate = first; candidate.color++;
    INDEX_CHECK(!tex_index_find(&candidate, 0, 0, 1, NULL), "format is indexed");
    candidate = first; candidate.palette = 0x02000000u;
    INDEX_CHECK(!tex_index_find(&candidate, 0, 0, 1, NULL), "palette address is indexed");
    INDEX_CHECK(!tex_index_find(&first, 0, 32, 1, NULL), "palette length is indexed");
    INDEX_CHECK(!tex_index_find(&first, 1, 0, 1, NULL), "cube state is indexed");
    candidate = first; candidate.levels = 2;
    INDEX_CHECK(tex_index_find(&candidate, 0, 0, 2, NULL) == &s_tex[0],
                "level fields remain ignored for level-zero 2D mode");

    entry = tex_index_find(&first, 0, 0, 1, NULL);
    entry = tex_slot(entry);
    memset(entry, 0, sizeof *entry);
    set_tex_key(entry, &first, 0, 0, 1);
    entry->last_use = 3;
    probes = 0;
    INDEX_CHECK(tex_index_find(&first, 0, 0, 1, &probes) == entry && probes == 1,
                "rewritten descriptor is reindexed");
    probes = 0;
    INDEX_CHECK(tex_index_find(&second, 0, 0, 1, &probes) == &s_tex[1] && probes == 2,
                "collision chain survives rewrite");

    cube = first;
    cube.offset = 0x03000000u;
    cube.levels = 3;
    entry = tex_slot(NULL);
    memset(entry, 0, sizeof *entry);
    set_tex_key(entry, &cube, 1, 0, 1);
    entry->last_use = 4;
    candidate = cube; candidate.levels = 2;
    INDEX_CHECK(!tex_index_find(&candidate, 1, 0, 1, NULL),
                "cube level count is indexed");
    discard_tex(tex_index_find(&second, 0, 0, 1, NULL));
    INDEX_CHECK(!tex_index_find(&second, 0, 0, 1, NULL),
                "discard removes descriptor");
    INDEX_CHECK(tex_index_find(&cube, 1, 0, 1, NULL) == &s_tex[1],
                "discard reindexes relocated entry");

    s_tex[0].last_use = 0;
    s_tex[1].last_use = 1;
    while (s_ntex < MAX_TEX) {
        candidate = first;
        candidate.offset = 0x10000000u + (uint32_t)s_ntex * 0x100u;
        INDEX_CHECK(!tex_index_find(&candidate, 0, 0, 1, NULL),
                    "full-cache fixture keys are unique");
        entry = tex_slot(NULL);
        memset(entry, 0, sizeof *entry);
        set_tex_key(entry, &candidate, 0, 0, 1);
        entry->last_use = (uint32_t)s_ntex + 1;
    }
    replacement = first;
    replacement.offset = 0x70000000u;
    entry = tex_slot(NULL);
    memset(entry, 0, sizeof *entry);
    set_tex_key(entry, &replacement, 0, 0, 1);
    INDEX_CHECK(!tex_index_find(&first, 0, 0, 1, NULL),
                "LRU eviction removes old descriptor");
    INDEX_CHECK(tex_index_find(&replacement, 0, 0, 1, NULL) == entry,
                "LRU replacement is indexed");
    INDEX_CHECK(tex_index_find(&cube, 1, 0, 1, NULL) != NULL,
                "LRU replacement preserves other descriptors");

    memset(s_tex_index, 0, sizeof s_tex_index);
    memset(s_tex, 0, MAX_TEX * sizeof *s_tex);
    s_ntex = 0;
    s_tex_mips = 1;
    candidate = first;
    candidate.offset = 0x71000000u;
    candidate.levels = 3;
    entry = tex_slot(NULL);
    memset(entry, 0, sizeof *entry);
    set_tex_key(entry, &candidate, 0, 0, 3);
    INDEX_CHECK(tex_index_find(&candidate, 0, 0, 3, NULL) == entry,
                "mip descriptor is indexed");
    candidate.levels = 2;
    INDEX_CHECK(!tex_index_find(&candidate, 0, 0, 3, NULL),
                "mip declared level count is indexed");
    candidate.levels = 3;
    INDEX_CHECK(!tex_index_find(&candidate, 0, 0, 2, NULL),
                "mip uploaded level count is indexed");

    puts("texture descriptor index passed");
    ok = 1;
done:
    free(seen);
    if (s_tex) {
        for (i = 0; i < (unsigned)s_ntex; ++i)
            release_tex(&s_tex[i]);
        memset(s_tex, 0, MAX_TEX * sizeof *s_tex);
    }
    memset(s_tex_index, 0, sizeof s_tex_index);
    s_ntex = 0;
    s_tex_snapshot_bytes = 0;
    s_tex_mips = saved_mips;
    s_tex_index_enabled = saved_index_enabled;
#undef INDEX_CHECK
    return ok;
}
VkImageView bruteforce_d3d11_test_texture(const Nv2aTexture *texture,
                                                         int cube, unsigned stage,
                                                         unsigned *levels)
{
    float width, height;
    return get_texture(texture, cube, stage, &width, &height, levels);
}
VkSampler bruteforce_d3d11_test_sampler(uint32_t addr_u, uint32_t addr_v,
                                                   uint32_t filter, uint32_t control0,
                                                   unsigned levels)
{
    return get_sampler(addr_u, addr_v, filter, control0, levels, 0, 0);
}
#endif

static const Nv2aBackend s_backend = { d3d_clear, d3d_draw, d3d_flip };
static const Nv2aBackendExt s_backend_ext = { d3d_xdraw, d3d_xdraw_vsh, d3d_vsh_readback,
                                              d3d_vsh_raw_ok, d3d_flip_readback, d3d_zpass,
                                              d3d_zpass_count, d3d_zpass_report, d3d_poll,
                                              NV2A_BACKEND_CAP_WINDOW_CLIP };

int bruteforce_d3d11_install(void)
{
    static int installed;
    const char *warp = getenv("RECOMP_D3D11_WARP");
    const char *mulzero = getenv("RECOMP_GPU_VSH_MULZERO");
    const char *tex_gpu = getenv("RECOMP_GPU_TEX_DECODE");
    const char *tex_log = getenv("RECOMP_GPU_TEXLOG");
    const char *tex_approx = getenv("RECOMP_GPU_TEX_CACHE_APPROX");
    const char *tex_index = getenv("RECOMP_GPU_TEX_INDEX");
    const char *tex_bounds = getenv("RECOMP_GPU_TEXTURE_BOUNDS");
    const char *tex_mips = getenv("RECOMP_GPU_MIPS");
    const char *tex_aniso = getenv("RECOMP_GPU_ANISO");
    const char *tex_fxaa = getenv("RECOMP_GPU_FXAA");
    const char *tex_msaa = getenv("RECOMP_GPU_MSAA");
    const char *shader_diag = getenv("RECOMP_GPU_SHADER_DIAG");
    const char *depth_texture = getenv("RECOMP_GPU_DEPTH_TEXTURE");
    const char *stencil_alias = getenv("RECOMP_GPU_STENCIL_ALIAS");
    const char *direct_present = getenv("RECOMP_GPU_DIRECT_PRESENT");
    const char *skip_clean_readback = getenv("RECOMP_GPU_SKIP_CLEAN_READBACK");
    GpuScaleConfig scale;
    Tex *tex;

    if (installed)
        return 1;
#ifdef RECOMP_DEBUG_TOOLS
    halo2_screenshot_runtime_init();
#endif

    if (depth_texture && *depth_texture && strcmp(depth_texture, "0") != 0 &&
        strcmp(depth_texture, "1") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_DEPTH_TEXTURE must be 0 or 1\n");
        return 0;
    }
    if (stencil_alias && *stencil_alias && strcmp(stencil_alias, "0") != 0 &&
        strcmp(stencil_alias, "1") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_STENCIL_ALIAS must be 0 or 1\n");
        return 0;
    }
    if (direct_present && *direct_present && strcmp(direct_present, "0") != 0 &&
        strcmp(direct_present, "1") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_DIRECT_PRESENT must be 0 or 1\n");
        return 0;
    }
    if (skip_clean_readback && *skip_clean_readback &&
        strcmp(skip_clean_readback, "0") != 0 && strcmp(skip_clean_readback, "1") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_SKIP_CLEAN_READBACK must be 0 or 1\n");
        return 0;
    }
    if (tex_approx && *tex_approx && strcmp(tex_approx, "0") != 0 &&
        strcmp(tex_approx, "1") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_TEX_CACHE_APPROX must be 0 or 1\n");
        return 0;
    }
    if (tex_index && *tex_index && strcmp(tex_index, "0") != 0 &&
        strcmp(tex_index, "1") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_TEX_INDEX must be 0 or 1\n");
        return 0;
    }
    if (tex_bounds && *tex_bounds && strcmp(tex_bounds, "0") != 0 &&
        strcmp(tex_bounds, "1") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_TEXTURE_BOUNDS must be 0 or 1\n");
        return 0;
    }
    if (tex_mips && *tex_mips && strcmp(tex_mips, "0") != 0 &&
        strcmp(tex_mips, "1") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_MIPS must be 0 or 1\n");
        return 0;
    }
    if (tex_aniso && *tex_aniso &&
        strcmp(tex_aniso, "0") != 0 && strcmp(tex_aniso, "1") != 0 &&
        strcmp(tex_aniso, "2") != 0 && strcmp(tex_aniso, "4") != 0 &&
        strcmp(tex_aniso, "8") != 0 && strcmp(tex_aniso, "16") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_ANISO must be 0, 1 (legacy 8x), 2, 4, 8 or 16\n");
        return 0;
    }
    if (tex_fxaa && *tex_fxaa && strcmp(tex_fxaa, "0") != 0 && strcmp(tex_fxaa, "1") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_FXAA must be 0 or 1\n");
        return 0;
    }
    if (tex_msaa && *tex_msaa &&
        strcmp(tex_msaa, "0") != 0 && strcmp(tex_msaa, "1") != 0 &&
        strcmp(tex_msaa, "2") != 0 && strcmp(tex_msaa, "4") != 0 &&
        strcmp(tex_msaa, "8") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_MSAA must be 0, 1 (off), 2, 4 or 8\n");
        return 0;
    }
    if (shader_diag && *shader_diag && strcmp(shader_diag, "0") != 0 &&
        strcmp(shader_diag, "1") != 0) {
        fprintf(stderr, "[GPU-D3D11] RECOMP_GPU_SHADER_DIAG must be 0 or 1\n");
        return 0;
    }
    if (!gpu_scale_prepare_config(&scale))
        return 0;
    if (scale.requested && direct_present && strcmp(direct_present, "0") == 0) {
        fprintf(stderr, "[GPU-SCALE] scaled rendering requires shared GPU presentation;"
                        " RECOMP_GPU_DIRECT_PRESENT cannot be 0\n");
        return 0;
    }
    if (scale.requested &&
        ((depth_texture && strcmp(depth_texture, "1") == 0) ||
         (stencil_alias && strcmp(stencil_alias, "1") == 0))) {
        fprintf(stderr, "[GPU-SCALE] scaled depth/stencil texture aliases are not supported;"
                        " disable RECOMP_GPU_DEPTH_TEXTURE and RECOMP_GPU_STENCIL_ALIAS\n");
        return 0;
    }
    if (!gpu_pscache_init())
        return 0;
    {
        static int prebuild_started;
        if (!prebuild_started) {
            prebuild_started = 1;
            rc_prebuild_start();
        }
    }
    tex = (Tex *)calloc(MAX_TEX, sizeof *tex);
    if (!tex) {
        fprintf(stderr, "[GPU-D3D11] cannot allocate the D3D11 texture cache;"
                        " configuration not committed\n");
        return 0;
    }
    if (!scale.requested && !gpu_scale_commit_config(&scale)) {
        fprintf(stderr, "[GPU-SCALE] cannot commit D3D11 configuration\n");
        free(tex);
        return 0;
    }
    if (scale.requested) {
        s_pending_scale = scale;
        s_scale_pending = 1;
    }
    s_warp = warp && strcmp(warp, "1") == 0;
    s_tex = tex;
    s_ntex = 0;
    s_tex_snapshot_bytes = 0;
    memset(s_tex_index, 0, sizeof s_tex_index);
    s_depth_texture = depth_texture && strcmp(depth_texture, "1") == 0;
    s_stencil_alias = stencil_alias && strcmp(stencil_alias, "1") == 0;
    s_skip_clean_readback = skip_clean_readback && strcmp(skip_clean_readback, "1") == 0;
    s_direct_present = (direct_present && strcmp(direct_present, "1") == 0) ||
                       (scale.requested && (!direct_present || !*direct_present));
    s_tex_gpu = !tex_gpu || strcmp(tex_gpu, "0") != 0;
    s_tex_log = tex_log && strcmp(tex_log, "1") == 0;
    s_tex_approx = tex_approx && strcmp(tex_approx, "1") == 0;
    s_tex_index_enabled = !tex_index || strcmp(tex_index, "0") != 0;
    s_tex_strict_bounds = tex_bounds && strcmp(tex_bounds, "1") == 0;
    const char *physical_reads = getenv("RECOMP_GPU_PHYSICAL_TEXTURE_READS");
    s_tex_physical_read = physical_reads && strcmp(physical_reads, "1") == 0;
    s_tex_mips = tex_mips && strcmp(tex_mips, "1") == 0;
    if (!tex_aniso || !*tex_aniso || strcmp(tex_aniso, "0") == 0)
        s_tex_aniso = 0;
    else if (strcmp(tex_aniso, "1") == 0)
        s_tex_aniso = 8; /* legacy RECOMP_GPU_ANISO=1 */
    else
        s_tex_aniso = atoi(tex_aniso);
    if (s_tex_aniso >= 2 && !s_tex_mips)
        s_tex_mips = 1;
    halo2_fxaa_set_enabled(tex_fxaa && strcmp(tex_fxaa, "1") == 0);
    halo2_smaa_set_enabled(getenv("RECOMP_GPU_SMAA") && strcmp(getenv("RECOMP_GPU_SMAA"), "1") == 0);
    if ((halo2_fxaa_enabled() || halo2_smaa_enabled()) && !(direct_present && strcmp(direct_present, "0") == 0))
        s_direct_present = 1;
    if (!tex_msaa || !*tex_msaa || strcmp(tex_msaa, "0") == 0 || strcmp(tex_msaa, "1") == 0)
        s_msaa_want = 1;
    else
        s_msaa_want = (UINT)atoi(tex_msaa);
    s_shader_diag = shader_diag && strcmp(shader_diag, "1") == 0;
    if (s_tex_approx)
        fprintf(stderr, "[GPU-D3D11] experimental approximate texture cache enabled;"
                        " texture rewrites can be missed\n");
    if (!s_tex_index_enabled)
        fprintf(stderr, "[GPU-D3D11] exact texture descriptor index disabled;"
                        " using diagnostic linear reference lookup\n");
    if (s_tex_strict_bounds)
        fprintf(stderr, "[GPU-D3D11] texture spans require registered logical bounds\n");
    if (s_tex_mips)
        fprintf(stderr, "[GPU-MIPS] experimental guest mip chains enabled;"
                        " CPU reference remains level 0\n");
    if (s_tex_aniso)
        fprintf(stderr, "[GPU-MIPS] anisotropic filtering %dx %s\n",
                s_tex_aniso,
                s_tex_mips ? "enabled for eligible mipped samplers"
                           : "inactive without mip chains");
    if (s_msaa_want > 1)
        fprintf(stderr, "[GPU-D3D11] requested MSAA %ux (clamped to device support at create)\n",
                (unsigned)s_msaa_want);
    if (halo2_smaa_enabled())
        fprintf(stderr, "[SMAA] enabled (applied at present, in place of FXAA)\n");
    else if (halo2_fxaa_enabled())
        fprintf(stderr, "[FXAA] enabled (applied at present)\n");
    s_vsh_flags = mulzero && strcmp(mulzero, "1") == 0 ? GPU_VSH_MULZERO : 0;
    s_vsh_sync = getenv("RECOMP_GPU_VSH_SYNC") && strcmp(getenv("RECOMP_GPU_VSH_SYNC"), "1") == 0;
    s_zpass_async = !getenv("RECOMP_GPU_ZPASS") || strcmp(getenv("RECOMP_GPU_ZPASS"), "sync") != 0;
#ifdef H2_BUGCAPTURE
    /* The capture build (a player's PC: no RECOMP_* switches): data\zpass_sync.txt waits for every visibility
     * report, to test whether glows flicker because a report is still pending when the game reads it (#13). */
    if (GetFileAttributesA("data\\zpass_sync.txt") != INVALID_FILE_ATTRIBUTES)
        s_zpass_async = 0;
    fprintf(stderr, "[GPU-D3D11] visibility reports: %s\n", s_zpass_async ? "asynchronous" : "synchronous (zpass_sync.txt)");
#endif
    nv2a_backend_ext_register(&s_backend_ext);
    nv2a_backend_register(&s_backend);
    installed = 1;
    fprintf(stderr, "[GPU] Direct3D 11 back end registered (RECOMP_GPU=d3d11%s)\n",
            s_warp ? ", WARP" : "");
    if (s_depth_texture)
        fprintf(stderr, "[GPU-D3D11] experimental D24 depth texture aliases enabled\n");
    if (s_stencil_alias)
        fprintf(stderr, "[GPU-D3D11] experimental packed D24S8 texture aliases enabled\n");
    if (s_direct_present)
        fprintf(stderr, "[GPU-D3D11] shared GPU presentation enabled;"
                        " guest visibility retained\n");
    if (s_skip_clean_readback)
        fprintf(stderr, "[GPU-D3D11] exact guest-coherent 32-bit readback elision enabled;"
                        " dirty, scaled and diagnostic frames retain readback\n");
    return 1;
}

#ifdef H2_BUGCAPTURE
/* The bug capture's GPU summary (bugcapture.c writes it into info.txt): the adapter and its driver, video
 * memory budget and use right now, and the texture cache with the hi-res pack's share of it. */
void h2cap_gpu_info(FILE *f)
{
    IDXGIDevice *dxdev = NULL;
    IDXGIAdapter *ad = NULL;
    int i, hires = 0, pending = 0, orig = 0, killable = 0;
    if (!f)
        return;
    if (s_dev && SUCCEEDED(ID3D11Device_QueryInterface(s_dev, &IID_IDXGIDevice, (void **)&dxdev)) && dxdev &&
        SUCCEEDED(IDXGIDevice_GetAdapter(dxdev, &ad)) && ad) {
        DXGI_ADAPTER_DESC d;
        LARGE_INTEGER umd;
        IDXGIAdapter3 *a3 = NULL;
        char name[256];
        if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &d))) {
            WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, name, sizeof name, NULL, NULL);
            fprintf(f, "adapter: %s (vendor %04X device %04X)\n", name, d.VendorId, d.DeviceId);
            fprintf(f, "adapter memory: dedicated %.0f MB, shared %.0f MB\n",
                    d.DedicatedVideoMemory / 1048576.0, d.SharedSystemMemory / 1048576.0);
        }
        if (SUCCEEDED(IDXGIAdapter_CheckInterfaceSupport(ad, &IID_IDXGIDevice, &umd)))
            fprintf(f, "driver version: %u.%u.%u.%u\n", HIWORD(umd.HighPart), LOWORD(umd.HighPart),
                    HIWORD(umd.LowPart), LOWORD(umd.LowPart));
        if (SUCCEEDED(IDXGIAdapter_QueryInterface(ad, &IID_IDXGIAdapter3, (void **)&a3)) && a3) {
            DXGI_QUERY_VIDEO_MEMORY_INFO mi;
            if (SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(a3, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi)))
                fprintf(f, "video memory (local): budget %.0f MB, in use %.0f MB, reserved %.0f MB\n",
                        mi.Budget / 1048576.0, mi.CurrentUsage / 1048576.0, mi.CurrentReservation / 1048576.0);
            if (SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(a3, 0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &mi)))
                fprintf(f, "video memory (shared): budget %.0f MB, in use %.0f MB\n",
                        mi.Budget / 1048576.0, mi.CurrentUsage / 1048576.0);
            IDXGIAdapter3_Release(a3);
        }
        IDXGIAdapter_Release(ad);
    }
    if (dxdev)
        IDXGIDevice_Release(dxdev);
    for (i = 0; i < s_ntex; i++) {
        hires += s_tex[i].hires != 0;
        pending += s_tex[i].pack_pending != 0;
        orig += s_tex[i].hires && s_tex[i].orig_srv != NULL;
        killable += s_tex[i].hires && s_tex[i].orig_srv == NULL;
    }
    fprintf(f, "texture cache: %d entries, %d with a hi-res replacement (%d keep the original, %d do not),"
               " %d replacements still loading; snapshots %.1f MB; parked %d (%.1f MB)\n",
            s_ntex, hires, orig, killable, pending, s_tex_snapshot_bytes / 1048576.0, s_npark,
            s_park_bytes / 1048576.0);
    fprintf(f, "hi-res pack active: %d\n", texpack_enabled());
    fprintf(f, "visibility reports: %s\n", s_zpass_async ? "asynchronous" : "synchronous");
}
#endif

