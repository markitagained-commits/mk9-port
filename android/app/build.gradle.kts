// android-port (2026-11-28). Builds the code-free libmain.so (app/, MK9_ANDROID_TARGET = main) for arm64-v8a with the
// NDK and packages it with SDL's Java glue (sdk/thirdparty/sdl3/android-project, fetched by tools/fetch_thirdparty.py).
//
// The APK holds NO code generated from default.xex and no data from the disc: the game is libmk9game.so, which the
// player builds on their own PC from their own disc and imports in the launcher (docs/android-game-module.md). So
// this project builds anywhere (public CI included) without game files.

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

// The ABI id libmk9game.so must carry (tools/android_game_abi.py abi-id) and the commit, for the launcher's checks.
fun runText(vararg cmd: String): String = try {
    val p = ProcessBuilder(*cmd).directory(repoRoot).redirectErrorStream(true).start()
    val out = p.inputStream.bufferedReader().readText().trim()
    if (p.waitFor() == 0) out else ""
} catch (e: Exception) { "" }
val gameAbiId = runText("python3", "tools/android_game_abi.py", "abi-id")
val portCommit = System.getenv("GITHUB_SHA") ?: runText("git", "rev-parse", "HEAD")
val writeBuildInfo by tasks.registering {
    val out = File(gameFileListDir, "mk9_build.properties")
    inputs.property("abi", gameAbiId)
    inputs.property("commit", portCommit)
    outputs.file(out)
    doLast {
        out.parentFile.mkdirs()
        out.writeText("abi_id=$gameAbiId\ncommit=$portCommit\n")
    }
}
tasks.matching { it.name == "preBuild" }.configureEach { dependsOn(writeBuildInfo) }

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
                    // libmain.so without game code (app/cmake/mk9_rexglue_nogame.cmake).
                    "-DMK9_ANDROID_TARGET=main"
                )
                // CI: MK9_CCACHE=1 compiles through ccache.
                if (System.getenv("MK9_CCACHE") == "1") {
                    arguments += listOf("-DCMAKE_C_COMPILER_LAUNCHER=ccache", "-DCMAKE_CXX_COMPILER_LAUNCHER=ccache")
                }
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
