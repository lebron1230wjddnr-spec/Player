// jni_bridge.cpp — Kotlin ↔ C++ 연결 다리(JNI)
// Kotlin의 NativeCore.xxx() 호출 → 여기 함수 → nds::Nds 코어
#include <jni.h>
#include <cctype>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <unistd.h>
#include <vector>
#include "nds.h"

static nds::Nds* gEmu = nullptr;

// ───────────── 꺼짐(크래시) 기록 ─────────────
// 앱이 C++ 쪽 오류로 갑자기 꺼지면, 그 순간의 정보를 파일에 남김 → 다음 실행 때 화면에 보여 줌
// (사용자가 logcat 없이도 원인을 알려 줄 수 있게)
static int gCrashFd = -1;
static volatile const char* gPhase = "시작 전";
static struct sigaction gOldActions[32];

static void putStr(const char* s) { if (gCrashFd >= 0) { ssize_t r = write(gCrashFd, s, strlen(s)); (void)r; } }
static void putHex(uint64_t v) {
    char b[19] = "0x"; for (int i = 0; i < 16; ++i) b[2 + i] = "0123456789ABCDEF"[(v >> ((15 - i) * 4)) & 15];
    b[18] = 0; putStr(b);
}

static void crashHandler(int sig, siginfo_t* info, void* ctx) {
    putStr("네이티브 오류로 종료됨\n신호: ");
    putStr(sig == SIGSEGV ? "SIGSEGV(잘못된 메모리 접근)" : sig == SIGBUS ? "SIGBUS(파일/메모리 읽기 실패)" :
           sig == SIGABRT ? "SIGABRT(강제 중단)" : sig == SIGILL ? "SIGILL" : sig == SIGFPE ? "SIGFPE(0으로 나눔 등)" : "기타");
    putStr("\n주소: "); putHex(uint64_t(uintptr_t(info ? info->si_addr : nullptr)));
    putStr("\n단계: "); putStr(const_cast<const char*>(gPhase));
    if (gEmu) {
        putStr("\n게임: "); putStr(gEmu->info().gameCode.c_str());
        putStr("\nARM9 PC: "); putHex(gEmu->arm9.currentPc());
        putStr("  ARM7 PC: "); putHex(gEmu->arm7.currentPc());
    }
    putStr("\n");
    if (gCrashFd >= 0) { fsync(gCrashFd); close(gCrashFd); gCrashFd = -1; }
    // 원래 처리기(안드로이드 기본)로 넘겨서 정상적으로 종료 처리
    struct sigaction* old = (sig < 32) ? &gOldActions[sig] : nullptr;
    if (old && (old->sa_flags & SA_SIGINFO) && old->sa_sigaction) old->sa_sigaction(sig, info, ctx);
    else if (old && old->sa_handler != SIG_DFL && old->sa_handler != SIG_IGN && old->sa_handler) old->sa_handler(sig);
    else { signal(sig, SIG_DFL); raise(sig); }
}
static std::mutex gLock;   // UI 스레드(버튼)와 에뮬 스레드(프레임 실행)가 동시에 건드리지 않도록

static nds::Nds& emu() { if (!gEmu) gEmu = new nds::Nds(); return *gEmu; }

extern "C" {

// 앱 시작 때 한 번: 기록할 파일 경로를 알려 주고 처리기 설치
JNIEXPORT void JNICALL
Java_com_example_ndsemu_NativeCore_installCrashHandler(JNIEnv* env, jobject, jstring path) {
    const char* p = env->GetStringUTFChars(path, nullptr);
    if (gCrashFd >= 0) close(gCrashFd);
    gCrashFd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600);   // 미리 열어 둠 (오류 순간엔 파일 열기가 위험)
    env->ReleaseStringUTFChars(path, p);
    struct sigaction sa{};
    sa.sa_sigaction = crashHandler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE}) sigaction(sig, &sa, &gOldActions[sig]);
}

JNIEXPORT jstring JNICALL
Java_com_example_ndsemu_NativeCore_loadRom(JNIEnv* env, jobject, jbyteArray data) {
    jsize n = env->GetArrayLength(data);
    std::vector<uint8_t> buf(static_cast<size_t>(n));
    env->GetByteArrayRegion(data, 0, n, reinterpret_cast<jbyte*>(buf.data()));
    std::string err;
    std::lock_guard<std::mutex> g(gLock);
    return emu().loadRom(std::move(buf), err) ? nullptr : env->NewStringUTF(err.c_str());
}

// 큰 ROM(수백 MB)용: 파일을 통째로 복사하지 않고 필요한 부분만 읽음 → 메모리·시간 절약
// fd는 코어가 복제해서 보관하므로 호출한 쪽(Kotlin)이 바로 닫아도 됨
JNIEXPORT jstring JNICALL
Java_com_example_ndsemu_NativeCore_loadRomFd(JNIEnv* env, jobject, jint fd) {
    std::string err;
    std::lock_guard<std::mutex> g(gLock);
    gPhase = "ROM 불러오기(파일 연결·직접 부팅)";
    return emu().loadRomFile(fd, err) ? nullptr : env->NewStringUTF(err.c_str());
}

JNIEXPORT void JNICALL
Java_com_example_ndsemu_NativeCore_runFrame(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> g(gLock);
    gPhase = "게임 실행(프레임)";
    emu().runFrame();
    gPhase = "프레임 사이";
}

JNIEXPORT void JNICALL
Java_com_example_ndsemu_NativeCore_copyScreens(JNIEnv* env, jobject, jintArray top, jintArray bottom) {
    std::lock_guard<std::mutex> g(gLock);
    constexpr jsize px = nds::kWidth * nds::kHeight;
    env->SetIntArrayRegion(top, 0, px, reinterpret_cast<const jint*>(emu().topScreen()));
    env->SetIntArrayRegion(bottom, 0, px, reinterpret_cast<const jint*>(emu().bottomScreen()));
}

JNIEXPORT void JNICALL
Java_com_example_ndsemu_NativeCore_setKeys(JNIEnv*, jobject, jint mask) {
    std::lock_guard<std::mutex> g(gLock);
    emu().setKeys(uint32_t(mask));
}

JNIEXPORT void JNICALL
Java_com_example_ndsemu_NativeCore_setTouch(JNIEnv*, jobject, jboolean down, jint x, jint y) {
    std::lock_guard<std::mutex> g(gLock);
    emu().setTouch(down, x, y);
}

JNIEXPORT jstring JNICALL
Java_com_example_ndsemu_NativeCore_status(JNIEnv* env, jobject) {
    std::lock_guard<std::mutex> g(gLock);
    std::string s = emu().loaded() ? ("[" + emu().info().title + "] " + emu().status()) : emu().status();
    return env->NewStringUTF(s.c_str());
}

// 소리 꺼내기: 스테레오 short 배열(L R L R…)에 채우고, 채운 프레임 수를 돌려줌
JNIEXPORT jint JNICALL
Java_com_example_ndsemu_NativeCore_readAudio(JNIEnv* env, jobject, jshortArray out) {
    jsize n = env->GetArrayLength(out);
    std::vector<int16_t> buf(static_cast<size_t>(n));
    size_t frames;
    {
        std::lock_guard<std::mutex> g(gLock);
        frames = emu().readAudio(buf.data(), static_cast<size_t>(n / 2));
    }
    env->SetShortArrayRegion(out, 0, static_cast<jsize>(frames * 2), buf.data());
    return static_cast<jint>(frames);
}

JNIEXPORT jstring JNICALL
Java_com_example_ndsemu_NativeCore_gameId(JNIEnv* env, jobject) {
    std::lock_guard<std::mutex> g(gLock);
    std::string id = emu().info().gameCode + "_" + emu().info().title;   // 세이브 파일 이름용
    for (char& c : id) if (!isalnum(static_cast<unsigned char>(c)) && c != '_') c = '_';
    return env->NewStringUTF(id.c_str());
}

JNIEXPORT void JNICALL
Java_com_example_ndsemu_NativeCore_loadSave(JNIEnv* env, jobject, jbyteArray data) {
    jsize n = env->GetArrayLength(data);
    std::vector<uint8_t> buf(static_cast<size_t>(n));
    env->GetByteArrayRegion(data, 0, n, reinterpret_cast<jbyte*>(buf.data()));
    std::lock_guard<std::mutex> g(gLock);
    emu().loadSave(buf);
}

// 세이브가 바뀌었으면 내용을 돌려주고 '바뀜' 표시를 지움. 안 바뀌었으면 null
JNIEXPORT jbyteArray JNICALL
Java_com_example_ndsemu_NativeCore_takeSaveIfDirty(JNIEnv* env, jobject) {
    std::lock_guard<std::mutex> g(gLock);
    if (!emu().saveDirty()) return nullptr;
    const auto& s = emu().saveData();
    jbyteArray arr = env->NewByteArray(static_cast<jsize>(s.size()));
    env->SetByteArrayRegion(arr, 0, static_cast<jsize>(s.size()), reinterpret_cast<const jbyte*>(s.data()));
    emu().clearSaveDirty();
    return arr;
}

} // extern "C"
