import java.util.Properties

plugins {
    id("com.android.application")
}

// ----------------------------------------------------------------------------
// Versioning: keep in sync with the release tag / commit log (vMAJOR.MINOR.PATCH).
// versionCode = MAJOR*10000 + MINOR*100 + PATCH  ->  1.10.0 = 11000 (monotonic for the store).
// ----------------------------------------------------------------------------
val appVersionMajor = 1
val appVersionMinor = 10
val appVersionPatch = 0

// ----------------------------------------------------------------------------
// Release signing: NEVER commit keystores or passwords.
// Values are read (in order) from environment variables or from an untracked
// `keystore.properties` at the repository root (gitignored):
//   HPP_KEYSTORE_FILE / storeFile, HPP_KEYSTORE_PASSWORD / storePassword,
//   HPP_KEY_ALIAS / keyAlias,       HPP_KEY_PASSWORD / keyPassword
// If nothing is configured, assembleRelease produces an UNSIGNED APK.
// ----------------------------------------------------------------------------
val keystoreProps = Properties().apply {
    val f = rootProject.file("keystore.properties")
    if (f.isFile) f.inputStream().use { load(it) }
}

fun signingValue(envName: String, propName: String): String? =
    System.getenv(envName)?.takeIf { it.isNotBlank() }
        ?: keystoreProps.getProperty(propName)?.takeIf { it.isNotBlank() }

val releaseStoreFile = signingValue("HPP_KEYSTORE_FILE", "storeFile")
val releaseStorePassword = signingValue("HPP_KEYSTORE_PASSWORD", "storePassword")
val releaseKeyAlias = signingValue("HPP_KEY_ALIAS", "keyAlias")
val releaseKeyPassword = signingValue("HPP_KEY_PASSWORD", "keyPassword")
val hasReleaseSigning = listOf(releaseStoreFile, releaseStorePassword, releaseKeyAlias, releaseKeyPassword)
    .all { it != null } && rootProject.file(releaseStoreFile!!).isFile

android {
    namespace = "com.heropingpong.vr"
    compileSdk = 34
    ndkVersion = "29.0.14206865"

    defaultConfig {
        applicationId = "com.heropingpong.vr"
        minSdk = 29
        // Meta Horizon Store requires targetSdk >= 32; 34 satisfies it.
        targetSdk = 34
        versionCode = appVersionMajor * 10000 + appVersionMinor * 100 + appVersionPatch
        versionName = "$appVersionMajor.$appVersionMinor.$appVersionPatch"

        ndk {
            abiFilters += listOf("arm64-v8a")
            // Ship native symbol tables with bundles so store/crash tooling can symbolicate.
            debugSymbolLevel = "SYMBOL_TABLE"
        }

        externalNativeBuild {
            cmake {
                cppFlags += listOf("-std=c++17")
            }
        }
    }

    signingConfigs {
        if (hasReleaseSigning) {
            create("release") {
                storeFile = rootProject.file(releaseStoreFile!!)
                storePassword = releaseStorePassword
                keyAlias = releaseKeyAlias
                keyPassword = releaseKeyPassword
                enableV1Signing = true
                enableV2Signing = true
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false   // no Java/Kotlin code (android:hasCode="false")
            isDebuggable = false      // Meta VRC: release builds must not be debuggable
            isJniDebuggable = false
            if (hasReleaseSigning) {
                signingConfig = signingConfigs.getByName("release")
            }
        }
        debug {
            isDebuggable = true
            isJniDebuggable = true
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
        }
    }

    buildFeatures {
        prefab = true
    }

    packaging {
        jniLibs {
            pickFirsts += listOf("**/libopenxr_loader.so")
        }
    }
}

dependencies {
    implementation("org.khronos.openxr:openxr_loader_for_android:1.1.65")
}
