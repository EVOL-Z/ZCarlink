plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.zcarlink.bridge"
    // minSdk=29 (Android 10) ~ Android 17 (纯 64 位兼容，零 32 位 native 库，极简无冗余依赖)
    compileSdk = 34

    defaultConfig {
        applicationId = "com.zcarlink.bridge"
        minSdk = 29
        targetSdk = 34
        versionCode = 35
        versionName = "2.20.0"
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"))
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }

    applicationVariants.all {
        val ver = versionName ?: "0.0.0"
        outputs.all {
            val impl = this as? com.android.build.gradle.internal.api.BaseVariantOutputImpl
            impl?.outputFileName = "ZCarlink_v${ver}.apk"
        }
    }
}

dependencies {
    // 零外部庞大 UI 库依赖，仅使用 Android 10+ 原生框架 API，APK 体积 < 200KB
}
