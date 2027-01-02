
plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.asaudio.dlms"
    compileSdk = 35

    defaultConfig {
    applicationId = "com.asaudio.dlms"
    minSdk = 29
    targetSdk = 35
    versionCode = 6
    versionName = "1.4.1"

    externalNativeBuild {
        cmake {
            arguments += "-DANDROID_STL=c++_shared"
        }
    }
}

    // Kunci tanda tangan tetap. Nilainya datang dari GitHub Secrets lewat
    // workflow; file kunci dan password TIDAK disimpan di repo.
    val keystorePath = System.getenv("AS_KEYSTORE_FILE")
    if (!keystorePath.isNullOrEmpty()) {
        signingConfigs {
            getByName("debug") {
                storeFile = file(keystorePath)
                storePassword = System.getenv("AS_KEYSTORE_PASSWORD")
                keyAlias = "asaudio"
                keyPassword = System.getenv("AS_KEYSTORE_PASSWORD")
            }
        }
    }

    buildFeatures {
        prefab = true
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }
}

dependencies {
    implementation("com.google.oboe:oboe:1.11.2")
}
