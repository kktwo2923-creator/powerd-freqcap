plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.kotlin.android)
    alias(libs.plugins.kotlin.compose)
}

android {
    namespace = "com.ktwo.freqcap"
    compileSdk = 36

    defaultConfig {
        applicationId = "com.ktwo.freqcap"
        minSdk = 30
        targetSdk = 36
        versionCode = 123
        versionName = "1.0.20"
    }

    buildFeatures {
        compose = true
        buildConfig = true
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    fun signingValue(name: String): String? =
        providers.gradleProperty(name).orNull ?: providers.environmentVariable(name).orNull
    val releaseStorePassword = signingValue("FREQCAP_STORE_PASSWORD")
    val releaseKeyPassword = signingValue("FREQCAP_KEY_PASSWORD")
    if (!releaseStorePassword.isNullOrEmpty() && !releaseKeyPassword.isNullOrEmpty()) {
        signingConfigs.create("release") {
            storeFile = file(signingValue("FREQCAP_KEYSTORE") ?: "../ktwo.jks")
            storePassword = releaseStorePassword
            keyAlias = signingValue("FREQCAP_KEY_ALIAS") ?: "ktwo"
            keyPassword = releaseKeyPassword
        }
    }

    buildTypes {
        release {
            // 本地沙箱内存吃紧时可用 -PnoMinify 跳过 R8（服务器/CI 正常构建不带该参数）
            isMinifyEnabled = !providers.gradleProperty("noMinify").isPresent
            isShrinkResources = !providers.gradleProperty("noMinify").isPresent
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro",
            )
            signingConfig = signingConfigs.findByName("release")
        }
    }

    packaging {
        resources.excludes += setOf("/META-INF/{AL2.0,LGPL2.1}")
    }
}

kotlin {
    jvmToolchain(17)
}

dependencies {
    // shapes 是纯绘制库，排除它带入的 Compose 1.12（本工程用 1.10.x，API 兼容）
    implementation(libs.kyant.shapes) { isTransitive = false }
    implementation(libs.miuix.ui)
    implementation(libs.miuix.preference)
    implementation(libs.miuix.icons)
    implementation(libs.androidx.activity.compose)
    implementation(libs.kotlinx.coroutines.android)
    implementation(libs.androidx.lifecycle.runtime.compose)
    implementation(libs.androidx.lifecycle.viewmodel.compose)
    implementation("androidx.core:core-ktx:1.13.1")

    // 纯 JVM 单测：状态解析与新鲜度判定（不依赖 Android 设备）
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303")
}
