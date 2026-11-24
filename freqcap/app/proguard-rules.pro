# 保留 Compose / MiuiX 反射用到的部分（默认规则已覆盖大部分场景）
-dontwarn org.jetbrains.annotations.**
-keep class top.yukonga.miuix.kmp.** { *; }
-keepclassmembers class ** {
    @androidx.compose.runtime.Composable <methods>;
}
