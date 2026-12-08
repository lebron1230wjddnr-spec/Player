plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.example.ndsemu"
    compileSdk = 35
    ndkVersion = "27.2.12479018" // [추측] 설치된 NDK 버전에 맞게 조정

    defaultConfig {
        applicationId = "com.example.ndsemu"
        minSdk = 26            // 안드로이드 8.0 이상
        targetSdk = 35
        versionCode = 1
        // 버전 이름에 빌드한 커밋을 붙임 → 오류 보고에서 어떤 빌드인지 바로 알 수 있음
        versionName = "0.2-" + (System.getenv("GITHUB_SHA")?.take(7) ?: "local")
        ndk { abiFilters += listOf("arm64-v8a", "x86_64") } // 실기기 + 에뮬레이터
        externalNativeBuild { cmake { cppFlags += "-O2" } }
    }
    buildTypes {
        // 에뮬레이터는 디버그 빌드에서도 C++ 최적화가 없으면 매우 느림
        debug { externalNativeBuild { cmake { arguments += "-DCMAKE_BUILD_TYPE=Release" } } }
        release { isMinifyEnabled = false }
    }
    externalNativeBuild {
        cmake { path = file("src/main/cpp/CMakeLists.txt"); version = "3.22.1" }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    buildFeatures { buildConfig = true }
}
