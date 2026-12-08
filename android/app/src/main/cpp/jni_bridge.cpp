// jni_bridge.cpp — Kotlin ↔ C++ 연결 다리(JNI)
// Kotlin의 NativeCore.xxx() 호출 → 여기 함수 → nds::Nds 코어
#include <jni.h>
#include <cctype>
#include <mutex>
#include <vector>
#include "nds.h"

static nds::Nds* gEmu = nullptr;
static std::mutex gLock;   // UI 스레드(버튼)와 에뮬 스레드(프레임 실행)가 동시에 건드리지 않도록

static nds::Nds& emu() { if (!gEmu) gEmu = new nds::Nds(); return *gEmu; }

extern "C" {

JNIEXPORT jstring JNICALL
Java_com_example_ndsemu_NativeCore_loadRom(JNIEnv* env, jobject, jbyteArray data) {
    jsize n = env->GetArrayLength(data);
    std::vector<uint8_t> buf(static_cast<size_t>(n));
    env->GetByteArrayRegion(data, 0, n, reinterpret_cast<jbyte*>(buf.data()));
    std::string err;
    std::lock_guard<std::mutex> g(gLock);
    return emu().loadRom(std::move(buf), err) ? nullptr : env->NewStringUTF(err.c_str());
}

// 큰 ROM(수백 MB)용: 파일을 통째로 복사하지 않고 mmap으로 연결 → 메모리·시간 절약
// fd는 호출한 쪽(Kotlin)이 닫음. mmap은 fd를 닫아도 유지됨
JNIEXPORT jstring JNICALL
Java_com_example_ndsemu_NativeCore_loadRomFd(JNIEnv* env, jobject, jint fd) {
    std::string err;
    std::lock_guard<std::mutex> g(gLock);
    return emu().loadRomFile(fd, err) ? nullptr : env->NewStringUTF(err.c_str());
}

JNIEXPORT void JNICALL
Java_com_example_ndsemu_NativeCore_runFrame(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> g(gLock);
    emu().runFrame();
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
