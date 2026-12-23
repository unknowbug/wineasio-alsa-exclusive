#include <windows.h>
#include <stdio.h>
#include <math.h>
#include <stdint.h>
#include <ole2.h>

static const GUID CLSID_DEFAULT = {
    0x48d0c522, 0xbfcc, 0x45cc,
    {0x8b, 0x84, 0x17, 0xf2, 0x5f, 0x33, 0xe6, 0xe8}
};
static const GUID CLSID_XMOS = {
    0x81cdd6ce, 0xcfea, 0x4eea,
    {0xb6, 0xf1, 0x88, 0xfc, 0x0c, 0xec, 0xce, 0x02}
};
static const GUID CLSID_BEHRINGER = {
    0x8f2f1492, 0xc427, 0x4d04,
    {0xbd, 0x21, 0x22, 0xf2, 0x08, 0x8e, 0x12, 0x68}
};
static const GUID IID_IUnknown_Local = {
    0x00000000, 0x0000, 0x0000,
    {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}
};

typedef long ASIOBool;
typedef long ASIOError;
typedef struct { long isInput; long channelNum; void *buffers[2]; } ASIOBufferInfo;
typedef struct { long channel; ASIOBool isInput; ASIOBool isActive; long channelGroup;
                 long type; char name[32]; } ASIOChannelInfo;
typedef struct { double speed; unsigned long long systemTime; unsigned long long samplePosition;
                 double sampleRate; unsigned long flags; char reserved[12]; } AsioTimeInfo;
typedef struct { double speed; unsigned long long timeCodeSamples; unsigned long flags;
                 char future[64]; } ASIOTimeCode;
typedef struct { long reserved[4]; AsioTimeInfo timeInfo; ASIOTimeCode timeCode; } ASIOTime;
typedef struct {
    void (*bufferSwitch)(long index, ASIOBool directProcess);
    void (*sampleRateDidChange)(double rate);
    long (*asioMessage)(long selector, long value, void *message, double *opt);
    ASIOTime *(*bufferSwitchTimeInfo)(ASIOTime *params, long index, ASIOBool directProcess);
} ASIOCallbacks;

typedef struct IWineASIO IWineASIO;
typedef struct IWineASIOVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IWineASIO *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(IWineASIO *);
    ULONG (STDMETHODCALLTYPE *Release)(IWineASIO *);
    LONG (STDMETHODCALLTYPE *Init)(IWineASIO *, void *);
    void (STDMETHODCALLTYPE *GetDriverName)(IWineASIO *, char *);
    LONG (STDMETHODCALLTYPE *GetDriverVersion)(IWineASIO *);
    void (STDMETHODCALLTYPE *GetErrorMessage)(IWineASIO *, char *);
    LONG (STDMETHODCALLTYPE *Start)(IWineASIO *);
    LONG (STDMETHODCALLTYPE *Stop)(IWineASIO *);
    LONG (STDMETHODCALLTYPE *GetChannels)(IWineASIO *, LONG *, LONG *);
    LONG (STDMETHODCALLTYPE *GetLatencies)(IWineASIO *, LONG *, LONG *);
    LONG (STDMETHODCALLTYPE *GetBufferSize)(IWineASIO *, LONG *, LONG *, LONG *, LONG *);
    LONG (STDMETHODCALLTYPE *CanSampleRate)(IWineASIO *, double);
    LONG (STDMETHODCALLTYPE *GetSampleRate)(IWineASIO *, double *);
    LONG (STDMETHODCALLTYPE *SetSampleRate)(IWineASIO *, double);
    LONG (STDMETHODCALLTYPE *GetClockSources)(IWineASIO *, void *, LONG *);
    LONG (STDMETHODCALLTYPE *SetClockSource)(IWineASIO *, LONG);
    LONG (STDMETHODCALLTYPE *GetSamplePosition)(IWineASIO *, void *, void *);
    LONG (STDMETHODCALLTYPE *GetChannelInfo)(IWineASIO *, ASIOChannelInfo *);
    LONG (STDMETHODCALLTYPE *CreateBuffers)(IWineASIO *, ASIOBufferInfo *, LONG, LONG, ASIOCallbacks *);
    LONG (STDMETHODCALLTYPE *DisposeBuffers)(IWineASIO *);
    LONG (STDMETHODCALLTYPE *ControlPanel)(IWineASIO *);
    LONG (STDMETHODCALLTYPE *Future)(IWineASIO *, LONG, void *);
    LONG (STDMETHODCALLTYPE *OutputReady)(IWineASIO *);
} IWineASIOVtbl;
struct IWineASIO { const IWineASIOVtbl *lpVtbl; };

static ASIOBufferInfo bufinfo[2];
static long bufsize;
static volatile long calls;
static double phase;
static double step;
static long long pos;

static void fill(long index)
{
    int32_t *l = (int32_t *)bufinfo[0].buffers[index];
    int32_t *r = (int32_t *)bufinfo[1].buffers[index];
    long i;
    for (i = 0; i < bufsize; i++) {
        double s = 0.03 * sin(phase);
        phase += step;
        if (phase > 6.283185307179586) phase -= 6.283185307179586;
        int32_t v = (int32_t)(s * 2147483647.0);
        if (l) l[i] = v;
        if (r) r[i] = v;
    }
    calls++;
}

static void cb_switch(long index, ASIOBool direct) { (void)direct; fill(index); }
static void cb_rate(double rate) { (void)rate; }
static long cb_message(long selector, long value, void *message, double *opt)
{
    (void)value; (void)message; (void)opt;
    if (selector == 1 && value == 7) return 1;
    if (selector == 7) return 1;
    if (selector == 1 && value == 8) return 0;
    if (selector == 8) return 0;
    if (selector == 1 && value == 3) return 1;
    return 0;
}
static ASIOTime *cb_switch_ti(ASIOTime *t, long index, ASIOBool direct)
{
    (void)t; (void)direct; fill(index); return t;
}

int main(int argc, char **argv)
{
    const GUID *clsid = &CLSID_DEFAULT;
    IWineASIO *a = NULL;
    ASIOCallbacks cbs = { cb_switch, cb_rate, cb_message, cb_switch_ti };
    ASIOChannelInfo ci;
    char name[128] = {0};
    LONG min, max, pref, gran, nin, nout, r;
    double rate = 0;
    int i;
    DWORD ms = argc > 3 ? (DWORD)atoi(argv[3]) : 2000;

    if (argc > 1) {
        if (!strcmp(argv[1], "xmos")) clsid = &CLSID_XMOS;
        else if (!strcmp(argv[1], "behringer")) clsid = &CLSID_BEHRINGER;
    }
    CoInitialize(NULL);
    if (FAILED(CoCreateInstance(clsid, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IUnknown_Local, (void **)&a))) {
        puts("CoCreateInstance failed"); return 1;
    }
    if (!a->lpVtbl->Init(a, NULL)) { puts("Init failed"); return 1; }
    a->lpVtbl->GetDriverName(a, name);
    a->lpVtbl->GetChannels(a, &nin, &nout);
    a->lpVtbl->GetBufferSize(a, &min, &max, &pref, &gran);
    if (argc > 2) {
        r = a->lpVtbl->SetSampleRate(a, atof(argv[2]));
        printf("SetSampleRate(%s)=%ld\n", argv[2], r);
        if (r != 0) { a->lpVtbl->Release(a); return 2; }
    }
    a->lpVtbl->GetSampleRate(a, &rate);
    printf("driver=%s in=%ld out=%ld buf=%ld/%ld/%ld gran=%ld rate=%.0f\n",
           name, nin, nout, min, max, pref, gran, rate);
    bufsize = pref;
    bufinfo[0].isInput = 0; bufinfo[0].channelNum = 0;
    bufinfo[1].isInput = 0; bufinfo[1].channelNum = 1;
    if (a->lpVtbl->CreateBuffers(a, bufinfo, 2, bufsize, &cbs) != 0) {
        puts("CreateBuffers failed"); a->lpVtbl->Release(a); return 3;
    }
    for (i = 0; i < 2; i++) {
        memset(&ci, 0, sizeof(ci));
        ci.channel = i; ci.isInput = 0;
        r = a->lpVtbl->GetChannelInfo(a, &ci);
        printf("channel %d info=%ld type=%ld name=%s active=%ld\n", i, r, ci.type, ci.name, ci.isActive);
    }
    step = 2.0 * 3.141592653589793 * 440.0 / rate;
    if (argc > 4 && !strcmp(argv[4], "switch")) {
        double rates[] = { 44100, 192000, 44100, 48000 };
        int n;
        for (n = 0; n < 4; n++) {
            DWORD t0, start_ms;
            long before = calls;
            step = 2.0 * 3.141592653589793 * 440.0 / rates[n];
            if (a->lpVtbl->SetSampleRate(a, rates[n]) != 0) {
                printf("switch SetSampleRate %.0f failed\n", rates[n]);
                return 6;
            }
            t0 = GetTickCount();
            if (a->lpVtbl->Start(a) != 0) { puts("switch Start failed"); return 7; }
            start_ms = GetTickCount() - t0;
            Sleep(1000);
            a->lpVtbl->Stop(a);
            printf("switch cycle %d rate=%.0f start_ms=%lu callbacks=%ld\n",
                   n, rates[n], (unsigned long)start_ms, calls - before);
        }
        a->lpVtbl->DisposeBuffers(a);
        a->lpVtbl->Release(a);
        CoUninitialize();
        return calls > 0 ? 0 : 5;
    }
    if (a->lpVtbl->Start(a) != 0) { puts("Start failed"); return 4; }
    Sleep(ms);
    a->lpVtbl->Stop(a);
    printf("callbacks=%ld\n", calls);
    a->lpVtbl->DisposeBuffers(a);
    a->lpVtbl->Release(a);
    CoUninitialize();
    return calls > 0 ? 0 : 5;
}
