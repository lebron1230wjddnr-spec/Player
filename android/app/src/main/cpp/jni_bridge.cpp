// jni_bridge.cpp — Kotlin ↔ C++ 연결 다리(JNI)
// Kotlin의 NativeCore.xxx() 호출 → 여기 함수 → nds::Nds 코어
#include <jni.h>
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

} // extern "C"
