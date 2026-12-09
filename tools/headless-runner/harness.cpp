// Headless melonDS runner for debugging (not part of the project).
// usage: harness <rom> <sav> <frames> <outdir> [key schedule...]
//   key schedule item: NAME@start-end   e.g. A@300-305  START@400-405
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <string>
#include <vector>
#include <memory>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <fstream>

#include "NDS.h"
#include "NDSCart.h"
#include "Args.h"
#include "Platform.h"
#include "SPI_Firmware.h"
#include "GPU3D_Soft.h"

using namespace melonDS;

static std::string g_savPath;
static bool g_verbose = true;
static melonDS::NDS* g_nds;
static u8 R8(u32 a){ auto& c=g_nds->ARM9; if (((a ^ c.DTCMBase) & ~(c.DTCMMask)) == 0 || (a - c.DTCMBase) < 0x4000) return c.DTCM[(a - c.DTCMBase) & 0x3FFF]; return g_nds->ARM9Read8(a);} 
static u32 R32(u32 a){ return R8(a)|(R8(a+1)<<8)|(R8(a+2)<<16)|(R8(a+3)<<24);}

namespace melonDS::Platform
{
struct FileHandle { FILE* f; };
void SignalStop(StopReason reason, void*) { fprintf(stderr, "[stop] reason=%d\n", (int)reason); }
std::string GetLocalFilePath(const std::string& f) { return f; }
FileHandle* OpenFile(const std::string& path, FileMode mode)
{
    const char* m = "rb";
    if ((mode & FileMode::ReadWrite) == FileMode::ReadWrite) m = (mode & FileMode::Preserve) ? "r+b" : "w+b";
    else if (mode & FileMode::Write) m = (mode & FileMode::Append) ? "ab" : "wb";
    FILE* f = fopen(path.c_str(), m);
    if (!f) return nullptr;
    return new FileHandle{f};
}
FileHandle* OpenLocalFile(const std::string& path, FileMode mode) { return OpenFile(path, mode); }
bool FileExists(const std::string& n) { FILE* f = fopen(n.c_str(), "rb"); if (f) fclose(f); return f != nullptr; }
bool LocalFileExists(const std::string& n) { return FileExists(n); }
bool CheckFileWritable(const std::string&) { return true; }
bool CheckLocalFileWritable(const std::string&) { return true; }
bool CloseFile(FileHandle* h) { if (!h) return false; fclose(h->f); delete h; return true; }
bool IsEndOfFile(FileHandle* h) { return feof(h->f); }
bool FileReadLine(char* s, int c, FileHandle* h) { return fgets(s, c, h->f) != nullptr; }
u64 FilePosition(FileHandle* h) { return _ftelli64(h->f); }
bool FileSeek(FileHandle* h, s64 o, FileSeekOrigin org) { int w = org == FileSeekOrigin::Start ? SEEK_SET : org == FileSeekOrigin::Current ? SEEK_CUR : SEEK_END; return _fseeki64(h->f, o, w) == 0; }
void FileRewind(FileHandle* h) { rewind(h->f); }
u64 FileRead(void* d, u64 s, u64 c, FileHandle* h) { return fread(d, s, c, h->f); }
bool FileFlush(FileHandle* h) { return fflush(h->f) == 0; }
u64 FileWrite(const void* d, u64 s, u64 c, FileHandle* h) { return fwrite(d, s, c, h->f); }
u64 FileWriteFormatted(FileHandle* h, const char* fmt, ...) { va_list a; va_start(a, fmt); int r = vfprintf(h->f, fmt, a); va_end(a); return r; }
u64 FileLength(FileHandle* h) { auto p = _ftelli64(h->f); _fseeki64(h->f, 0, SEEK_END); auto l = _ftelli64(h->f); _fseeki64(h->f, p, SEEK_SET); return l; }
void Log(LogLevel level, const char* fmt, ...)
{
    if (!g_verbose && level < LogLevel::Warn) return;
    va_list a; va_start(a, fmt); fprintf(stderr, "[log%d] ", (int)level); vfprintf(stderr, fmt, a); va_end(a);
}
struct Thread { std::thread t; };
Thread* Thread_Create(std::function<void()> f) { return new Thread{std::thread(f)}; }
void Thread_Free(Thread* t) { if (t->t.joinable()) t->t.detach(); delete t; }
void Thread_Wait(Thread* t) { if (t->t.joinable()) t->t.join(); }
struct Semaphore { std::mutex m; std::condition_variable cv; int n = 0; };
Semaphore* Semaphore_Create() { return new Semaphore; }
void Semaphore_Free(Semaphore* s) { delete s; }
void Semaphore_Reset(Semaphore* s) { std::lock_guard l(s->m); s->n = 0; }
void Semaphore_Wait(Semaphore* s) { std::unique_lock l(s->m); s->cv.wait(l, [&]{ return s->n > 0; }); s->n--; }
bool Semaphore_TryWait(Semaphore* s, int ms) { std::unique_lock l(s->m); if (!s->cv.wait_for(l, std::chrono::milliseconds(ms), [&]{ return s->n > 0; })) return false; s->n--; return true; }
void Semaphore_Post(Semaphore* s, int c) { { std::lock_guard l(s->m); s->n += c; } s->cv.notify_all(); }
struct Mutex { std::mutex m; };
Mutex* Mutex_Create() { return new Mutex; }
void Mutex_Free(Mutex* m) { delete m; }
void Mutex_Lock(Mutex* m) { m->m.lock(); }
void Mutex_Unlock(Mutex* m) { m->m.unlock(); }
bool Mutex_TryLock(Mutex* m) { return m->m.try_lock(); }
void Sleep(u64 us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
u64 GetMSCount() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
u64 GetUSCount() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void WriteNDSSave(const u8* d, u32 len, u32 off, u32 wlen, void*)
{
    fprintf(stderr, "[save] write len=%u off=%u wlen=%u\n", len, off, wlen);
    FILE* f = fopen(g_savPath.c_str(), "wb"); if (f) { fwrite(d, 1, len, f); fclose(f); }
}
void WriteGBASave(const u8*, u32, u32, u32, void*) {}
void WriteFirmware(const Firmware&, u32, u32, void*) {}
void WriteDateTime(int, int, int, int, int, int, void*) {}
void MP_Begin(void*) {}
void MP_End(void*) {}
int MP_SendPacket(u8*, int, u64, void*) { return 0; }
int MP_RecvPacket(u8*, u64*, void*) { return 0; }
int MP_SendCmd(u8*, int, u64, void*) { return 0; }
int MP_SendReply(u8*, int, u64, u16, void*) { return 0; }
int MP_SendAck(u8*, int, u64, void*) { return 0; }
int MP_RecvHostPacket(u8*, u64*, void*) { return 0; }
u16 MP_RecvReplies(u8*, u64, u16, void*) { return 0; }
int Net_SendPacket(u8*, int, void*) { return 0; }
int Net_RecvPacket(u8*, void*) { return 0; }
void Camera_Start(int, void*) {}
void Camera_Stop(int, void*) {}
void Camera_CaptureFrame(int, u32*, int, int, bool, void*) {}
void Mic_Start(void*) {}
void Mic_Stop(void*) {}
int Mic_ReadInput(s16*, int, void*) { return 0; }
AACDecoder* AAC_Init() { return nullptr; }
void AAC_DeInit(AACDecoder*) {}
bool AAC_Configure(AACDecoder*, int, int) { return false; }
bool AAC_DecodeFrame(AACDecoder*, const void*, int, void*, int) { return false; }
bool Addon_KeyDown(KeyType, void*) { return false; }
void Addon_RumbleStart(u32, void*) {}
void Addon_RumbleStop(void*) {}
float Addon_MotionQuery(MotionQueryType, void*) { return 0; }
DynamicLibrary* DynamicLibrary_Load(const char*) { return nullptr; }
void DynamicLibrary_Unload(DynamicLibrary*) {}
void* DynamicLibrary_LoadFunction(DynamicLibrary*, const char*) { return nullptr; }
}

static void WriteBMP(const std::string& path, const u32* top, const u32* bot)
{
    const int w = 256, h = 384;
    std::vector<u8> px(w * h * 3);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            u32 c = y < 192 ? top[y * w + x] : bot[(y - 192) * w + x];
            int row = h - 1 - y; // bottom-up
            u8* p = &px[(row * w + x) * 3];
            p[0] = c & 0xFF; p[1] = (c >> 8) & 0xFF; p[2] = (c >> 16) & 0xFF;
        }
    u32 dataSize = px.size(), fileSize = 54 + dataSize;
    u8 hdr[54] = {'B','M'};
    memcpy(hdr + 2, &fileSize, 4); u32 off = 54; memcpy(hdr + 10, &off, 4);
    u32 ihs = 40; memcpy(hdr + 14, &ihs, 4); memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4);
    u16 planes = 1, bpp = 24; memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
    memcpy(hdr + 34, &dataSize, 4);
    FILE* f = fopen(path.c_str(), "wb"); fwrite(hdr, 1, 54, f); fwrite(px.data(), 1, px.size(), f); fclose(f);
}

struct KeyEv { int bit; int from, to; };
static int KeyBit(const std::string& n)
{
    const char* names[] = {"A","B","SELECT","START","RIGHT","LEFT","UP","DOWN","R","L","X","Y"};
    for (int i = 0; i < 12; i++) if (n == names[i]) return i;
    return -1;
}

int main(int argc, char** argv)
{
    if (argc < 5) { fprintf(stderr, "usage: harness rom sav frames outdir [KEY@a-b ...] [-q]\n"); return 1; }
    std::string romPath = argv[1]; g_savPath = argv[2]; int frames = atoi(argv[3]); std::string outdir = argv[4];
    std::vector<KeyEv> keys; int shotEvery = 60;
    for (int i = 5; i < argc; i++)
    {
        std::string a = argv[i];
        if (a == "-q") { g_verbose = false; continue; }
        if (a.rfind("shot=", 0) == 0) { shotEvery = atoi(a.c_str() + 5); continue; }
        auto at = a.find('@'), dash = a.find('-', at);
        keys.push_back({KeyBit(a.substr(0, at)), atoi(a.substr(at + 1, dash - at - 1).c_str()), atoi(a.substr(dash + 1).c_str())});
    }

    std::ifstream rf(romPath, std::ios::binary | std::ios::ate);
    u32 romLen = rf.tellg(); rf.seekg(0);
    auto rom = std::make_unique<u8[]>(romLen); rf.read((char*)rom.get(), romLen);

    std::unique_ptr<u8[]> sram; u32 sramLen = 0;
    if (FILE* sf = fopen(g_savPath.c_str(), "rb")) { fseek(sf, 0, SEEK_END); sramLen = ftell(sf); fseek(sf, 0, SEEK_SET); sram = std::make_unique<u8[]>(sramLen ? sramLen : 1); fread(sram.get(), 1, sramLen, sf); fclose(sf); }
    fprintf(stderr, "[harness] rom %u bytes, sav %u bytes\n", romLen, sramLen);

    NDSArgs args {};
    args.JIT = std::nullopt;
    auto nds = std::make_unique<NDS>(std::move(args), nullptr); g_nds = nds.get();

    NDSCart::NDSCartArgs cartargs { .SDCard = std::nullopt, .SRAM = std::move(sram), .SRAMLength = sramLen };
    auto cart = NDSCart::ParseROM(std::move(rom), romLen, nullptr, std::move(cartargs));
    if (!cart) { fprintf(stderr, "ParseROM failed\n"); return 2; }
    fprintf(stderr, "[harness] cart type=%d savelen=%u homebrew=%d\n", (int)cart->Type(), cart->GetSaveMemoryLength(), cart->GetHeader().IsHomebrew());
    nds->SetNDSCart(std::move(cart));
    nds->Reset();
    fprintf(stderr, "[harness] NeedsDirectBoot=%d\n", nds->NeedsDirectBoot());
    nds->SetupDirectBoot(romPath.substr(romPath.find_last_of("/\\") + 1));
    nds->Start();

    auto spitest = [&]()
    {
        // Same byte sequence the game sends (0x02003cac write / 0x02003b90 read), straight to the cart's SPI chip.
        auto* cart = nds->NDSCartSlot.GetCart();
        auto xfer = [&](std::vector<u8> bytes) {
            std::vector<u8> out;
            for (size_t i = 0; i < bytes.size(); i++) out.push_back(cart->SPIWrite(bytes[i], (u32)i, i + 1 == bytes.size()));
            return out;
        };
        auto st = xfer({0x05, 0x00});
        fprintf(stderr, "[spitest] status=%02X (0xFF would mean no chip)\n", st[1]);
        xfer({0x06});
        xfer({0x02, 0x1F, 0x00, 'U', 'S', 'A', 'V'});
        auto rd = xfer({0x03, 0x1F, 0x00, 0, 0, 0, 0});
        fprintf(stderr, "[spitest] read back @1F00: %c%c%c%c\n", rd[3], rd[4], rd[5], rd[6]);
        xfer({0x02, 0x00, 0x00, 'X'}); // write without write-enable must be ignored
        auto rd2 = xfer({0x03, 0x00, 0x00, 0});
        fprintf(stderr, "[spitest] write without WREN @0000 -> %02X (expect FF)\n", rd2[3]);
    };

    for (int fr = 1; fr <= frames; fr++)
    {
        u32 mask = 0xFFF;
        for (auto& k : keys) if (k.bit >= 0 && fr >= k.from && fr <= k.to) mask &= ~(1u << k.bit);
        nds->SetKeyMask(mask);
        nds->RunFrame();
        if (getenv("SPITEST") && fr == atoi(getenv("SPITEST"))) { spitest(); return 0; }
        if (getenv("CARDTRACE") && fr <= atoi(getenv("CARDTRACE")))
        {
            auto& cs = nds->NDSCartSlot;
            fprintf(stderr, "[card] f%d ROMCNT=%08X SPICNT=%04X cmd=", fr, cs.GetROMCnt(), cs.GetSPICnt());
            for (int i = 0; i < 8; i++) fprintf(stderr, "%02X", cs.GetROMCommand(i));
            fprintf(stderr, " PC=%08X r0=%08X r1=%08X r2=%08X r3=%08X lr=%08X\n", nds->ARM9.R[15], nds->ARM9.R[0], nds->ARM9.R[1], nds->ARM9.R[2], nds->ARM9.R[3], nds->ARM9.R[14]);
        }
        if (getenv("DUMPAT") && fr == frames)
        {
            u32 a = strtoul(getenv("DUMPAT"), nullptr, 16), n = getenv("DUMPLEN") ? strtoul(getenv("DUMPLEN"), nullptr, 16) : 0x40;
            fprintf(stderr, "[dump] %08X:", a);
            for (u32 i = 0; i < n; i++) { if (i % 32 == 0) fprintf(stderr, "\n  %08X ", a + i); fprintf(stderr, "%02X", R8(a + i)); }
            fprintf(stderr, "\n[regs] SP=%08X", nds->ARM9.R[13]);
            for (int i = 0; i < 16; i++) fprintf(stderr, " r%d=%08X", i, nds->ARM9.R[i]);
            fprintf(stderr, "\n[stack]");
            for (u32 i = 0; i < 0x80; i += 4) fprintf(stderr, " %08X", R32(nds->ARM9.R[13] + i));
            fprintf(stderr, "\n");
        }
        if (fr % shotEvery == 0 || fr == frames)
        {
            int fb = nds->GPU.FrontBuffer;
            WriteBMP(outdir + "/f" + std::to_string(fr) + ".bmp", nds->GPU.Framebuffer[fb][0].get(), nds->GPU.Framebuffer[fb][1].get());
            fprintf(stderr, "[harness] frame %d ARM9 PC=%08X ARM7 PC=%08X\n", fr, nds->ARM9.R[15], nds->ARM7.R[15]);
        }
    }
    return 0;
}
