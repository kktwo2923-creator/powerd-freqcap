#!/bin/sh
# 沙箱内 Android 构建统一入口：修正 HOME/TMPDIR/GRADLE_USER_HOME，避免上一会话遗留的只读目录
export HOME=/root/khome
export TMPDIR=/tmp
export JAVA_HOME=/usr/lib/jvm/java-17-openjdk
export GRADLE_USER_HOME=/root/gh
export ANDROID_USER_HOME=/root/khome/.android
export ANDROID_HOME=/opt/android-sdk
export ANDROID_SDK_ROOT=/opt/android-sdk
export PATH="$JAVA_HOME/bin:$PATH"
unset HTTP_PROXY HTTPS_PROXY http_proxy https_proxy
cd /root/freqcap || exit 1
echo "sdk.dir=/opt/android-sdk" > local.properties
/root/gradle-8.14.3/bin/gradle --no-daemon --console=plain "$@"
