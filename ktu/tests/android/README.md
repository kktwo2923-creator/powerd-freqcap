# ktufps Android 烟雾测试

在 arm64 Android 设备上运行两个短命的 `app_process64`，硬件 Canvas 把帧画到 64×64 的离屏 `ImageReader`。不安装 APK，也不需要操作屏幕。目标每 33ms 提交一次，另一个进程每 8ms 提交一次。脚本验证 PID/TID 归属、提交频率和事件数量，退出时验证状态和私有 tracefs 资源被清理。

需要 JDK、Android SDK（示例用 35）、`d8`、已编译的 arm64 `ktufps`，以及可运行探针的 Android root/SELinux 权限。Linux 单元测试可直接 `make test`，不依赖这些条件。

```sh
# 在 ktu 目录执行。将 frames.jar、ktufps 和 verify.sh 复制到设备的一个新建临时目录。
make ktufps
SDK_JAR="$ANDROID_HOME/platforms/android-35/android.jar"
work=$(mktemp -d)
mkdir "$work/classes"
javac --release 8 -classpath "$SDK_JAR" -d "$work/classes" tests/android/HeadlessFrames.java
d8 --min-api 26 --lib "$SDK_JAR" --output "$work/frames.jar" "$work/classes/HeadlessFrames.class"
```

在设备的临时目录里（每个模式使用一个新目录）执行：

```sh
chmod 755 ./ktufps
chmod 644 ./frames.jar
/system/bin/sh ./verify.sh "$PWD" tracefs   # 分别可测 tracefs / ebpf / auto
```

某些 ROM 不允许 `app_process` 建立离屏硬件 Canvas，此时此夹具不可用，不等于采样后端不可用。该测试测的是缓冲提交，不是屏幕呈现。
