// melonDS::Platform for the port: files, threads, time, logging, save data and the
// microphone. Networking, cameras and add-ons are not used by the game.
#include "Platform.h"
#include "frontend/mic_blow.h"

#include <SDL3/SDL.h>

#ifdef _WIN32
#include <io.h>
#define access _access
#define W_OK 2
#define fseek64 _fseeki64
#define ftell64 _ftelli64
#else
#include <unistd.h>
#define fseek64 fseeko
#define ftell64 ftello
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>

#include "SPI_Firmware.h"

namespace rt {
bool frontend_blowing();
bool frontend_mic_active();   // the PC's microphone is open (F1 > Sonido)
int frontend_mic_read(int16_t *data, int count);
const std::string &base_dir();
extern std::string g_save_path;
}

namespace melonDS::Platform {

void SignalStop(StopReason reason, void *) {
    fprintf(stderr, "[melonDS] stop requested (%d)\n", (int)reason);
}

// ---------------------------------------------------------------- files

// melonDS's own files (the shader cache) live next to the executable.
std::string GetLocalFilePath(const std::string &filename) { return rt::base_dir() + filename; }

FileHandle *OpenFile(const std::string &path, FileMode mode) {
    if ((mode & (FileMode::ReadWrite | FileMode::Append)) == FileMode::None) return nullptr;
    bool exists = SDL_GetPathInfo(path.c_str(), nullptr);
    std::string m;
    bool keep = (mode & FileMode::NoCreate) || ((mode & FileMode::Preserve) && exists);
    if (mode & FileMode::Append) m = (mode & FileMode::Read) ? "a+" : "a";
    else if (!(mode & FileMode::Write)) m = "r";
    else if (keep) m = "r+";
    else m = (mode & FileMode::Read) ? "w+" : "w";
    if ((mode & FileMode::NoCreate) && !exists) return nullptr;
    if (!(mode & FileMode::Text)) m += 'b';
    return reinterpret_cast<FileHandle *>(fopen(path.c_str(), m.c_str()));
}

FileHandle *OpenLocalFile(const std::string &path, FileMode mode) {
    return OpenFile(GetLocalFilePath(path), mode);
}

bool FileExists(const std::string &name) { return SDL_GetPathInfo(name.c_str(), nullptr); }
bool LocalFileExists(const std::string &name) { return FileExists(GetLocalFilePath(name)); }
bool CheckFileWritable(const std::string &filepath) { return access(filepath.c_str(), W_OK) == 0; }
bool CheckLocalFileWritable(const std::string &filepath) {
    return CheckFileWritable(GetLocalFilePath(filepath));
}

static FILE *F(FileHandle *f) { return reinterpret_cast<FILE *>(f); }

bool CloseFile(FileHandle *file) { return fclose(F(file)) == 0; }
bool IsEndOfFile(FileHandle *file) { return feof(F(file)) != 0; }
bool FileReadLine(char *str, int count, FileHandle *file) { return fgets(str, count, F(file)) != nullptr; }
u64 FilePosition(FileHandle *file) { return (u64)ftell64(F(file)); }
bool FileSeek(FileHandle *file, s64 offset, FileSeekOrigin origin) {
    int w = origin == FileSeekOrigin::Start ? SEEK_SET : origin == FileSeekOrigin::Current ? SEEK_CUR : SEEK_END;
    return fseek64(F(file), offset, w) == 0;
}
void FileRewind(FileHandle *file) { rewind(F(file)); }
u64 FileRead(void *data, u64 size, u64 count, FileHandle *file) { return fread(data, size, count, F(file)); }
bool FileFlush(FileHandle *file) { return fflush(F(file)) == 0; }
u64 FileWrite(const void *data, u64 size, u64 count, FileHandle *file) {
    return fwrite(data, size, count, F(file));
}
u64 FileWriteFormatted(FileHandle *file, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(F(file), fmt, ap);
    va_end(ap);
    return n < 0 ? 0 : (u64)n;
}
u64 FileLength(FileHandle *file) {
    FILE *f = F(file);
    auto pos = ftell64(f);
    fseek64(f, 0, SEEK_END);
    auto len = ftell64(f);
    fseek64(f, pos, SEEK_SET);
    return (u64)len;
}

// ---------------------------------------------------------------- log

void Log(LogLevel level, const char *fmt, ...) {
    if (level == LogLevel::Debug) return;
    va_list ap;
    va_start(ap, fmt);
    fputs("[melonDS] ", stderr);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

// ---------------------------------------------------------------- threads

struct Thread {
    std::thread t;
};
Thread *Thread_Create(std::function<void()> func) { return new Thread{std::thread(std::move(func))}; }
void Thread_Free(Thread *thread) {
    if (thread->t.joinable()) thread->t.detach();
    delete thread;
}
void Thread_Wait(Thread *thread) {
    if (thread->t.joinable()) thread->t.join();
}

struct Semaphore {
    std::mutex m;
    std::condition_variable cv;
    int count = 0;
};
Semaphore *Semaphore_Create() { return new Semaphore; }
void Semaphore_Free(Semaphore *s) { delete s; }
void Semaphore_Reset(Semaphore *s) {
    std::lock_guard<std::mutex> l(s->m);
    s->count = 0;
}
void Semaphore_Wait(Semaphore *s) {
    std::unique_lock<std::mutex> l(s->m);
    s->cv.wait(l, [s] { return s->count > 0; });
    s->count--;
}
bool Semaphore_TryWait(Semaphore *s, int timeout_ms) {
    std::unique_lock<std::mutex> l(s->m);
    if (!s->cv.wait_for(l, std::chrono::milliseconds(timeout_ms), [s] { return s->count > 0; })) return false;
    s->count--;
    return true;
}
void Semaphore_Post(Semaphore *s, int count) {
    {
        std::lock_guard<std::mutex> l(s->m);
        s->count += count;
    }
    s->cv.notify_all();
}

struct Mutex {
    std::mutex m;
};
Mutex *Mutex_Create() { return new Mutex; }
void Mutex_Free(Mutex *m) { delete m; }
void Mutex_Lock(Mutex *m) { m->m.lock(); }
void Mutex_Unlock(Mutex *m) { m->m.unlock(); }
bool Mutex_TryLock(Mutex *m) { return m->m.try_lock(); }

void Sleep(u64 usecs) { std::this_thread::sleep_for(std::chrono::microseconds(usecs)); }

static const auto g_t0 = std::chrono::steady_clock::now();
u64 GetMSCount() {
    return (u64)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_t0).count();
}
u64 GetUSCount() {
    return (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - g_t0).count();
}

// ---------------------------------------------------------------- saves

void WriteNDSSave(const u8 *savedata, u32 savelen, u32 writeoffset, u32 writelen, void *) {
    (void)writeoffset;
    (void)writelen;
    if (rt::g_save_path.empty()) return;
    std::string tmp = rt::g_save_path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return;
    bool ok = fwrite(savedata, 1, savelen, f) == savelen;
    ok = (fclose(f) == 0) && ok;
    if (ok && !SDL_RenamePath(tmp.c_str(), rt::g_save_path.c_str()))
        fprintf(stderr, "[rt] could not write the save file %s: %s\n", rt::g_save_path.c_str(), SDL_GetError());
}
void WriteGBASave(const u8 *, u32, u32, u32, void *) {}
void WriteFirmware(const Firmware &, u32, u32, void *) {}
void WriteDateTime(int, int, int, int, int, int, void *) {}

// ---------------------------------------------------------------- local wireless / network

void MP_Begin(void *) {}
void MP_End(void *) {}
int MP_SendPacket(u8 *, int, u64, void *) { return 0; }
int MP_RecvPacket(u8 *, u64 *, void *) { return 0; }
int MP_SendCmd(u8 *, int, u64, void *) { return 0; }
int MP_SendReply(u8 *, int, u64, u16, void *) { return 0; }
int MP_SendAck(u8 *, int, u64, void *) { return 0; }
int MP_RecvHostPacket(u8 *, u64 *, void *) { return 0; }
u16 MP_RecvReplies(u8 *, u64, u16, void *) { return 0; }
int Net_SendPacket(u8 *, int, void *) { return 0; }
int Net_RecvPacket(u8 *, void *) { return 0; }

// ---------------------------------------------------------------- camera, mic, AAC, add-ons

void Camera_Start(int, void *) {}
void Camera_Stop(int, void *) {}
void Camera_CaptureFrame(int, u32 *, int, int, bool, void *) {}

// The DS microphone. While the "blow" key is held: a recording of someone blowing into a
// microphone (melonDS's own, src/frontend/mic_blow.h), looped; white noise is not enough
// for Spirit Tracks, which looks for a breath (the Whirlwind, the flute). Otherwise the
// PC's microphone when enabled in the menu, or silence. The recording and the silence go
// at the rate the emulated console takes them (in fast forward too), a little at a time
// so that letting go of the key stops the breath at once; the PC's microphone gives what
// it has recorded since the last call.
static u64 g_mic_last_us;
static size_t g_blow_pos;
void Mic_Start(void *) { g_mic_last_us = GetUSCount(); }
void Mic_Stop(void *) {}
int Mic_ReadInput(s16 *data, int maxlength, void *) {
    constexpr int kChunk = 256;   // ~5 ms at 47.6 kHz
    if (rt::frontend_blowing()) {
        constexpr size_t len = sizeof(mic_blow) / sizeof(mic_blow[0]);
        int n = std::min(maxlength, kChunk);
        for (int i = 0; i < n; i++) {
            data[i] = mic_blow[g_blow_pos];
            if (++g_blow_pos >= len) g_blow_pos = 0;
        }
        g_mic_last_us = GetUSCount();
        return n;
    }
    g_blow_pos = 0;
    if (!rt::frontend_mic_active()) {   // silence
        int n = std::min(maxlength, kChunk);
        memset(data, 0, (size_t)n * sizeof(s16));
        return n;
    }
    u64 now = GetUSCount();
    u64 n = (now - g_mic_last_us) * 47605 / 1000000;
    if (n == 0) return 0;
    g_mic_last_us = now;
    if (n > (u64)maxlength) n = (u64)maxlength;
    u64 got = (u64)std::max(0, rt::frontend_mic_read(data, (int)n));
    for (u64 i = got; i < n; i++) data[i] = 0;
    return (int)n;
}

AACDecoder *AAC_Init() { return nullptr; }
void AAC_DeInit(AACDecoder *) {}
bool AAC_Configure(AACDecoder *, int, int) { return false; }
bool AAC_DecodeFrame(AACDecoder *, const void *, int, void *, int) { return false; }

bool Addon_KeyDown(KeyType, void *) { return false; }
void Addon_RumbleStart(u32, void *) {}
void Addon_RumbleStop(void *) {}
float Addon_MotionQuery(MotionQueryType, void *) { return 0.0f; }

DynamicLibrary *DynamicLibrary_Load(const char *) { return nullptr; }
void DynamicLibrary_Unload(DynamicLibrary *) {}
void *DynamicLibrary_LoadFunction(DynamicLibrary *, const char *) { return nullptr; }

}  // namespace melonDS::Platform
