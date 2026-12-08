plugins {
    id("com.android.application") version "9.1.1"
}

android {
    namespace = "cc.iccmc.epass.cast"
    compileSdk { version = release(36) { minorApiLevel = 1 } }
    ndkVersion = "27.3.13750724"
    externalNativeBuild.cmake {
        path = file("src/main/cpp/CMakeLists.txt")
        version = "3.22.1"
    }
    defaultConfig {
        applicationId = "cc.iccmc.epass.cast"
        minSdk = 29
        targetSdk = 36
        versionCode = 1
        versionName = "1.0"
        ndk { abiFilters += listOf("armeabi-v7a", "arm64-v8a", "x86", "x86_64") }
        externalNativeBuild.cmake {
            arguments += listOf("-DANDROID_STL=c++_static", "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON")
            targets += "castencoder"
        }
    }
}

dependencies {
    // ZXing 4.3.0 的扫码页通过 AndroidX 检查相机权限，其 POM 未声明这个运行时依赖。
    implementation("androidx.core:core:1.18.0")
    implementation("com.journeyapps:zxing-android-embedded:4.3.0")
    testImplementation("junit:junit:4.13.2")
}
