#pragma once
#include <cstdio>
#include <string>
#include <vector>

namespace powerd {
// 与 popen/pclose 等价，但固定用 /system/bin/sh（回退 /bin/sh）。
// bionic 的 popen 用 /system/bin/sh，glibc 的 popen 用 /bin/sh —— 后者在部分
// Android 上不存在，所有 dumpsys/getprop/ls 探测会静默失败（表现为"场景永不生效"）。
std::FILE* shell_popen(const std::string& cmd);
int shell_pclose(std::FILE* f);

// Platform boundary: Android implementation may be supplied by JNI/launcher.
class ForegroundProvider { public: virtual ~ForegroundProvider()=default; virtual std::string current_package() const=0; };
class EnvironmentForegroundProvider final : public ForegroundProvider { public: explicit EnvironmentForegroundProvider(std::string variable="POWERD_FOREGROUND_PACKAGE"):variable_(std::move(variable)){} std::string current_package() const override; private: std::string variable_; };
struct ExecutorResult { bool ok=false; bool changed=false; std::string message; };
class GovernorExecutor { public: virtual ~GovernorExecutor()=default; virtual ExecutorResult set(const std::string&,const std::string&)=0; };
class GpuExecutor { public: virtual ~GpuExecutor()=default; virtual ExecutorResult set(const std::string&,const std::string&)=0; };
class DryRunGovernorExecutor final : public GovernorExecutor { public: ExecutorResult set(const std::string&,const std::string&) override; const std::vector<std::string>& operations()const{return ops_;} private: std::vector<std::string> ops_; };
class DryRunGpuExecutor final : public GpuExecutor { public: ExecutorResult set(const std::string&,const std::string&) override; const std::vector<std::string>& operations()const{return ops_;} private: std::vector<std::string> ops_; };
}
