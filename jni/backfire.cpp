// backfire: api knalpot + suara saat gas dilepas (GTA SA Android arm64)
#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <android/log.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include "offsets.h"
#include "sound.h"
#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "backfire", __VA_ARGS__)

// ---- pengaturan ----
static const long MIN_GAS_MS = 1000;  // lama gas ditahan sebelum dilepas
static const int  GAS_ON     = 40;    // ambang gas (0-255)
static const long FLAME_MS   = 90;    // lama tiap letupan
static const long GAP_MS     = 110;   // jeda antar letupan

static uintptr_t base;
static void (*origProcess)();
static SLPlayItf play;
static SLAndroidSimpleBufferQueueItf queue;

static void initSound() {
    SLObjectItf eng, mix, player;
    SLEngineItf e;
    if (slCreateEngine(&eng, 0, nullptr, 0, nullptr, nullptr) != SL_RESULT_SUCCESS) return;
    (*eng)->Realize(eng, SL_BOOLEAN_FALSE);
    (*eng)->GetInterface(eng, SL_IID_ENGINE, &e);
    (*e)->CreateOutputMix(e, &mix, 0, nullptr, nullptr);
    (*mix)->Realize(mix, SL_BOOLEAN_FALSE);
    SLDataLocator_AndroidSimpleBufferQueue bq = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 1};
    SLDataFormat_PCM fmt = {SL_DATAFORMAT_PCM, 1, SL_SAMPLINGRATE_44_1,
        SL_PCMSAMPLEFORMAT_FIXED_16, SL_PCMSAMPLEFORMAT_FIXED_16,
        SL_SPEAKER_FRONT_CENTER, SL_BYTEORDER_LITTLEENDIAN};
    SLDataSource src = {&bq, &fmt};
    SLDataLocator_OutputMix om = {SL_DATALOCATOR_OUTPUTMIX, mix};
    SLDataSink sink = {&om, nullptr};
    const SLInterfaceID ids[1] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE};
    const SLboolean req[1] = {SL_BOOLEAN_TRUE};
    if ((*e)->CreateAudioPlayer(e, &player, &src, &sink, 1, ids, req) != SL_RESULT_SUCCESS) return;
    if ((*player)->Realize(player, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) return;
    (*player)->GetInterface(player, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &queue);
    (*player)->GetInterface(player, SL_IID_PLAY, &play);
}

static void bang() {
    if (!play || !queue) return;
    (*play)->SetPlayState(play, SL_PLAYSTATE_STOPPED);
    (*queue)->Clear(queue);
    (*queue)->Enqueue(queue, kPcm, sizeof kPcm);
    (*play)->SetPlayState(play, SL_PLAYSTATE_PLAYING);
}

static long nowMs() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static bool isCar(void *v) {
    return v && *(uintptr_t *)v == base + OFF_VTABLE + 16;
}

static void update() {
    static void *car = nullptr;
    static long gasSince = 0, next = 0;
    static int pops = 0;
    static bool flame = false;

    auto findVeh = (void *(*)(int, bool))(base + OFF_FINDVEH);
    auto getPad  = (void *(*)(int))(base + OFF_GETPAD);
    auto getGas  = (short (*)(void *))(base + OFF_GAS);
    auto doFx    = (void (*)(void *, float))(base + OFF_DO);
    auto stopFx  = (void (*)(void *))(base + OFF_STOP);

    void *veh = findVeh(-1, false);
    long now = nowMs();

    if (veh != car) {
        if (flame && isCar(car)) stopFx(car);
        car = veh; flame = false; pops = 0; gasSince = 0;
    }
    if (!isCar(veh)) return;

    if (getGas(getPad(0)) > GAS_ON) {
        if (!gasSince) gasSince = now;
    } else {
        if (gasSince && now - gasSince >= MIN_GAS_MS) {
            pops = 2 + rand() % 3;
            next = now;
        }
        gasSince = 0;
    }

    if (flame) {
        if (now >= next) {
            stopFx(veh);
            flame = false;
            next = now + GAP_MS;
        } else {
            doFx(veh, 1.0f);
        }
    } else if (pops > 0 && now >= next) {
        pops--;
        flame = true;
        next = now + FLAME_MS;
        doFx(veh, 1.0f);
        bang();
    }
}

static void hookedProcess() {
    origProcess();
    update();
}

static uintptr_t findBase() {
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[1024];
    uintptr_t result = 0;
    while (!result && fgets(line, sizeof line, f)) {
        unsigned long start, off;
        if (strstr(line, "/libGTASA.so") &&
            sscanf(line, "%lx-%*x %*s %lx", &start, &off) == 2 && off == 0) result = start;
    }
    fclose(f);
    return result;
}

static void *worker(void *) {
    for (int i = 0; i < 600 && !(base = findBase()); i++) usleep(100000);
    if (!base) { LOG("libGTASA.so tidak ditemukan"); return nullptr; }
    sleep(3);
    if (memcmp((void *)(base + OFF_DO), SIG_DO, sizeof SIG_DO)) {
        LOG("versi libGTASA berbeda, plugin tidak dipasang");
        return nullptr;
    }
    initSound();
    void **got = (void **)(base + OFF_GOT);
    uintptr_t page = sysconf(_SC_PAGESIZE);
    if (mprotect((void *)((uintptr_t)got & ~(page - 1)), page, PROT_READ | PROT_WRITE)) {
        LOG("mprotect gagal");
        return nullptr;
    }
    origProcess = (void (*)())*got;
    __atomic_store_n(got, (void *)hookedProcess, __ATOMIC_SEQ_CST);
    LOG("terpasang, suara %s", play ? "siap" : "gagal");
    return nullptr;
}

__attribute__((constructor)) static void init() {
    pthread_t t;
    if (!pthread_create(&t, nullptr, worker, nullptr)) pthread_detach(t);
}
