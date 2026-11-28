plugins {
    id("com.android.application")
}

android {
    namespace = "com.markita.mk9.extractor"
    compileSdk = 34

    defaultConfig {
        applicationId = "com.markita.mk9.extractor"
        minSdk = 26
        targetSdk = 34
        versionCode = 1
        versionName = "1.0"
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}
