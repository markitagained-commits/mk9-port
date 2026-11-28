// android-port (2026-11-28). Builds app/ (the game) for arm64-v8a with the NDK and packages libmain.so with SDL's
// Java glue (sdk/thirdparty/sdl3/android-project, fetched by tools/fetch_thirdparty.py, not committed).
//
// The game's code is generated from the player's own default.xex (tools/codegen.sh), and Renut's shader cache comes
// from a PC build of this tree (docs/android.md): neither is in the repository, so this project only builds on a
// machine that has made them. CI's android.yml does it when the MK9_XEX_URL secret is set.

plugins {
    id("com.android.application")
}

val repoRoot = rootProject.projectDir.parentFile
val sdlJava = File(repoRoot, "sdk/thirdparty/sdl3/android-project/app/src/main/java")
val gameFileListDir = layout.buildDirectory.dir("generated/mk9_assets").get().asFile

val copyGameFileList by tasks.registering(Copy::class) {
    from(File(repoRoot, "app/mk9_game_files.txt"), File(repoRoot, "app/mk9_android.toml"))
    into(gameFileListDir)
}
tasks.matching { it.name == "preBuild" }.configureEach { dependsOn(copyGameFileList) }

android {
    namespace = "com.markita.mk9"
    compileSdk = 35
    ndkVersion = (System.getenv("ANDROID_NDK_VERSION") ?: "27.2.12479018")

    defaultConfig {
        applicationId = "com.markita.mk9"
        minSdk = 29
        targetSdk = 35
        versionCode = 1
        versionName = "1.0.6-android.0"
        ndk {
            abiFilters += listOf("arm64-v8a")
        }
        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DANDROID_STL=c++_static",
                    "-DCMAKE_BUILD_TYPE=Release",
                    "-DREXGLUE_ENABLE_TRACY=OFF",
                    "-DREXGLUE_USE_VULKAN=ON",
                    "-DSA2_GLSLANG_VALIDATOR=${File(repoRoot, "out/glslang/StandAlone/glslangValidator")}",
                    "-DMK9_ANDROID_RENUT_SHADER_CACHE_CPP=${File(repoRoot, "out/pc/renut_gpu/shader_cache.cpp")}"
                )
                targets += listOf("mk9")
            }
        }
    }

    sourceSets["main"].java.srcDirs(sdlJava, "src/main/java")
    // The game file list (sizes and hashes, no game data) for SetupActivity's check, and the player's mk9.toml template
    // for the settings screen (Mk9Config): app/mk9_game_files.txt, app/mk9_android.toml.
    sourceSets["main"].assets.srcDirs(gameFileListDir)

    externalNativeBuild {
        cmake {
            path = File(repoRoot, "app/CMakeLists.txt")
            version = "3.31.6"
            buildStagingDirectory = File(repoRoot, "out/android-gradle")
        }
    }

    buildTypes {
        getByName("release") {
            isMinifyEnabled = false
            // Signed with the debug key so the APK installs; a release key is the user's to add.
            signingConfig = signingConfigs.getByName("debug")
        }
    }

    packaging {
        jniLibs {
            // libmain.so is mapped straight from the APK (page-aligned, uncompressed): less RAM, faster start.
            useLegacyPackaging = false
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}
