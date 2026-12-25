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
#include <sys/stat.h>

// ---- alamat untuk libGTASA.so kamu ----
static const uintptr_t OFF_PROCESS = 0x4d62d4;
static const uintptr_t OFF_VTABLE = 0x83bb40;
static const uintptr_t OFF_FINDVEH = 0x4efdec;
static const uintptr_t OFF_GETPAD = 0x4db628;
static const uintptr_t OFF_GAS = 0x4de358;
static const uintptr_t OFF_DUAL = 0x6aef7c;
static const uintptr_t OFF_CREATE = 0x43e520;
static const uintptr_t OFF_LOCAL = 0x4402c4;
static const uintptr_t OFF_PLAYKILL = 0x43f1f8;
static const uintptr_t OFF_MODELS = 0x850db8;  // penunjuk ke tabel model
static const uintptr_t OFF_FXMAN = 0x84c078;   // penunjuk ke g_fxMan
static const uintptr_t OFF_CONST = 0x43f6d8;
static const uintptr_t OFF_PLAY = 0x43f08c;
static const uintptr_t OFF_KILL = 0x43f2f0;
static const uintptr_t OFF_GOT = 0x840198;
static const uintptr_t OFF_SIG = 0x67efe8;
static const unsigned char SIG[16] = {0xff,0xc3,0x01,0xd1,0xe9,0x23,0x03,0x6d,0xf6,0x57,0x04,0xa9,0xf4,0x4f,0x05,0xa9};
#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "backfire", __VA_ARGS__)

// ---- pengaturan ----
static const long MIN_GAS_MS = 200;  // lama minimal gas ditekan
static const int  GAS_ON     = 40;   // ambang gas (0-255)
static const long FLAME_MS   = 250;  // lama api menyala
static const long GAP_MS     = 350;  // jeda antar letupan

static char dir[256];
static uintptr_t base;
static void (*origProcess)();
static SLPlayItf play;
static SLAndroidSimpleBufferQueueItf queue;

static SLEngineItf engine;
static SLObjectItf mix;
static uint32_t wavRate(), wavCh();

static void initSound() {
    SLObjectItf eng;
    if (slCreateEngine(&eng, 0, nullptr, 0, nullptr, nullptr) != SL_RESULT_SUCCESS) return;
    (*eng)->Realize(eng, SL_BOOLEAN_FALSE);
    (*eng)->GetInterface(eng, SL_IID_ENGINE, &engine);
    (*engine)->CreateOutputMix(engine, &mix, 0, nullptr, nullptr);
    (*mix)->Realize(mix, SL_BOOLEAN_FALSE);
}

static bool makePlayer(SLObjectItf &player) {
    if (!engine) return false;
    SLDataLocator_AndroidSimpleBufferQueue bq = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 1};
    SLDataFormat_PCM fmt = {SL_DATAFORMAT_PCM, wavCh(), wavRate() * 1000,
        SL_PCMSAMPLEFORMAT_FIXED_16, SL_PCMSAMPLEFORMAT_FIXED_16,
        wavCh() == 2 ? (SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT) : SL_SPEAKER_FRONT_CENTER,
        SL_BYTEORDER_LITTLEENDIAN};
    SLDataSource src = {&bq, &fmt};
    SLDataLocator_OutputMix om = {SL_DATALOCATOR_OUTPUTMIX, mix};
    SLDataSink sink = {&om, nullptr};
    const SLInterfaceID ids[1] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE};
    const SLboolean req[1] = {SL_BOOLEAN_TRUE};
    if ((*engine)->CreateAudioPlayer(engine, &player, &src, &sink, 1, ids, req) != SL_RESULT_SUCCESS) return false;
    if ((*player)->Realize(player, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) {
        (*player)->Destroy(player);
        player = nullptr;
        return false;
    }
    (*player)->GetInterface(player, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &queue);
    (*player)->GetInterface(player, SL_IID_PLAY, &play);
    return true;
}

// baca ulang otomatis kalau backfire.wav diganti (PCM 16-bit)
static uint8_t *wav;
static const uint8_t *pcm;
static uint32_t pcmLen, rate = 44100, channels = 1;

static uint32_t wavRate() { return rate; }
static uint32_t wavCh() { return channels; }

static bool loadWav() {
    static time_t stamp;
    char path[300];
    snprintf(path, sizeof path, "%s/backfire.wav", dir);
    struct stat st;
    if (stat(path, &st)) { LOG("tidak ada: %s", path); return false; }
    if (wav && st.st_mtime == stamp) return pcm != nullptr;
    FILE *f = fopen(path, "rb");
    if (!f || st.st_size < 44 || st.st_size > 4000000) { if (f) fclose(f); return false; }
    if (play) (*play)->SetPlayState(play, SL_PLAYSTATE_STOPPED);
    if (queue) (*queue)->Clear(queue);
    free(wav);
    pcm = nullptr;
    size_t size = st.st_size;
    wav = (uint8_t *)malloc(size);
    bool ok = wav && fread(wav, 1, size, f) == size;
    fclose(f);
    stamp = st.st_mtime;
    if (!ok || memcmp(wav, "RIFF", 4) || memcmp(wav + 8, "WAVE", 4)) return false;
    uint16_t format = 0, ch = 0, bits = 0;
    for (size_t p = 12; p + 8 <= size;) {
        uint32_t len;
        memcpy(&len, wav + p + 4, 4);
        if (len > size - p - 8) len = size - p - 8;
        if (!memcmp(wav + p, "fmt ", 4) && len >= 16) {
            memcpy(&format, wav + p + 8, 2);
            memcpy(&ch, wav + p + 10, 2);
            memcpy(&rate, wav + p + 12, 4);
            memcpy(&bits, wav + p + 22, 2);
        } else if (!memcmp(wav + p, "data", 4)) {
            pcm = wav + p + 8;
            pcmLen = len;
        }
        p += 8 + len + (len & 1);
    }
    if (format != 1 || bits != 16 || ch < 1 || ch > 2) pcm = nullptr;
    channels = ch;
    return pcm != nullptr;
}

static void bang() {
    static uint32_t curRate, curCh;
    static SLObjectItf player;
    if (!loadWav()) return;
    if (!player || rate != curRate || channels != curCh) {
        if (player) (*player)->Destroy(player);
        player = nullptr; play = nullptr; queue = nullptr;
        if (!makePlayer(player)) return;
        curRate = rate; curCh = channels;
    }
    (*play)->SetPlayState(play, SL_PLAYSTATE_STOPPED);
    (*queue)->Clear(queue);
    (*queue)->Enqueue(queue, pcm, pcmLen);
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

static void *active[2];
static long killAt;

static void note(const char *text, const char *name) {
    char path[300];
    snprintf(path, sizeof path, "%s/status.txt", dir);
    if (FILE *f = fopen(path, "w")) { fprintf(f, "%s %s\n", text, name); fclose(f); }
}

static void killFlame() {
    for (int i = 0; i < 2; i++) {
        if (active[i]) ((void (*)(void *))(base + OFF_KILL))(active[i]);
        active[i] = nullptr;
    }
}

// api: nama efek bisa diganti lewat efek.txt
static void flame(void *veh) {
    char name[64] = "nitro", path[300];
    snprintf(path, sizeof path, "%s/efek.txt", dir);
    if (FILE *f = fopen(path, "r")) {
        char tmp[64] = {0};
        if (fscanf(f, "%63s", tmp) == 1) strcpy(name, tmp);
        fclose(f);
    }
    char *v = (char *)veh;
    void **models = *(void ***)(base + OFF_MODELS);
    char *info = (char *)models[*(short *)(v + 0x32)];
    char *clump = *(char **)(v + 0x20);
    if (!info || !clump) {
        char msg[64];
        snprintf(msg, sizeof msg, "kosong: model=%d info=%d clump=%d", *(short *)(v + 0x32), !!info, !!clump);
        note(msg, name);
        return;
    }
    char *st = *(char **)(info + 0x90);
    char *frame = *(char **)(clump + 8);
    if (!st || !frame) { note("data knalpot kosong", name); return; }
    float pos[3];
    memcpy(pos, st + 0x48, sizeof pos);
    bool dual = ((bool (*)(void *))(base + OFF_DUAL))(veh);
    auto create = (void *(*)(void *, const char *, float *, void *, unsigned char))(base + OFF_CREATE);
    killFlame();
    for (int i = 0; i < (dual ? 2 : 1); i++) {
        float p[3] = {i ? -pos[0] : pos[0], pos[1], pos[2]};
        void *fx = create(*(void **)(base + OFF_FXMAN), name, p, frame + 0x20, 1);
        if (!fx) { note("efek gagal dibuat:", name); return; }
        ((void (*)(void *, unsigned char))(base + OFF_LOCAL))(fx, 1);
        ((void (*)(void *, unsigned char, float))(base + OFF_CONST))(fx, 1, 1.0f);
        ((void (*)(void *))(base + OFF_PLAY))(fx);
        active[i] = fx;
        killAt = nowMs() + FLAME_MS;
        note("api dibuat:", name);
    }
}

static void update() {
    static void *car = nullptr;
    static long gasSince = 0, next = 0;
    static int pops = 0;

    auto findVeh = (void *(*)(int, bool))(base + OFF_FINDVEH);
    auto getPad  = (void *(*)(int))(base + OFF_GETPAD);
    auto getGas  = (short (*)(void *))(base + OFF_GAS);

    void *veh = findVeh(-1, false);
    long now = nowMs();
    if (killAt && (now >= killAt || veh != car)) { killFlame(); killAt = 0; }
    if (veh != car) { car = veh; pops = 0; gasSince = 0; }
    if (!isCar(veh)) return;

    if (getGas(getPad(0)) > GAS_ON) {
        if (!gasSince) gasSince = now;
        pops = 0;
    } else {
        if (gasSince && now - gasSince >= MIN_GAS_MS) {
            pops = 1 + rand() % 2;
            next = now;
        }
        gasSince = 0;
    }

    if (pops > 0 && now >= next) {
        pops--;
        next = now + GAP_MS;
        flame(veh);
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
    if (memcmp((void *)(base + OFF_SIG), SIG, sizeof SIG)) {
        LOG("versi libGTASA berbeda, plugin tidak dipasang");
        return nullptr;
    }
    char pkg[128] = {0};
    if (FILE *f = fopen("/proc/self/cmdline", "r")) { fread(pkg, 1, sizeof pkg - 1, f); fclose(f); }
    pkg[strcspn(pkg, ":")] = 0;
    snprintf(dir, sizeof dir, "/storage/emulated/0/Android/data/%s/files/backfire", pkg);
    mkdir(dir, 0775);
    initSound();
    void **got = (void **)(base + OFF_GOT);
    uintptr_t page = sysconf(_SC_PAGESIZE);
    if (mprotect((void *)((uintptr_t)got & ~(page - 1)), page, PROT_READ | PROT_WRITE)) {
        LOG("mprotect gagal");
        return nullptr;
    }
    origProcess = (void (*)())*got;
    __atomic_store_n(got, (void *)hookedProcess, __ATOMIC_SEQ_CST);
    LOG("terpasang, folder: %s", dir);
    return nullptr;
}

__attribute__((constructor)) static void init() {
    pthread_t t;
    if (!pthread_create(&t, nullptr, worker, nullptr)) pthread_detach(t);
}
