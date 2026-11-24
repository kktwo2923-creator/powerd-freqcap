#!/usr/bin/env python3
# 从 socpk.com 的 /api/chips 数据生成 dore 的 profiles/<SoC>.toml。
#
# 用法：
#   python3 tools/gen_profiles_socpk.py            # 从网上下载最新的 /api/chips
#   python3 tools/gen_profiles_socpk.py chips.json  # 用本地缓存（离线/可复现）
#
# 甜点档规则（只有百分比，换机型不用改数字）：
#   * 中间/性能簇上限 = 该簇标称频率 × 72%
#     —— 依据：8E5 限频模块在 SM8850 上实测 M 簇甜点上沿 2611.2MHz / 3628.8MHz = 71.97%
#   * prime 簇下限 = 该簇标称频率 × 40%
#     —— 依据：同一模块把 XL 下限设成 1747.2MHz / 4396.8MHz = 39.7%（低于这个频段能效很差）
#   * prime 上限不设（交给 CPU_PCT_* / 游戏态决定）
import json
import os
import re
import sys
import urllib.request

API = "https://socpk.com/api/chips"
OUT_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "profiles")

# ro.board.platform 常见代号（只列有把握的；其余靠 ro.soc.model 的 SM/MT 号匹配）
PLATFORM_ALIAS = {
    "SM8850": ["canoe", "sun"],
    "SM8750": ["sun"],
    "SM8650": ["pineapple"],
    "SM8550": ["kalama"],
    "SM8475": ["cape"],
    "SM8450": ["taro"],
}

BRANDS = ("高通", "联发科")
TIERS = ("flagship", "sub-flagship")
MIN_YEAR = 2022


def fetch(path=None):
    if path:
        with open(path, "r", encoding="utf-8") as f:
            return json.load(f)
    req = urllib.request.Request(API, headers={"User-Agent": "Mozilla/5.0"})
    with urllib.request.urlopen(req, timeout=40) as r:
        return json.loads(r.read())


def norm_code(codenames):
    for c in codenames or []:
        if c in ("/", "") or not isinstance(c, str):
            continue
        m = re.match(r"^(SM\d{4}|MT\d{4}|S5E\d{4})", c)
        if m:
            return m.group(1)
    return None


def cluster_freqs(meta):
    out = []
    for cl in meta.get("clusters") or []:
        label = cl.get("label") or ""
        m = re.search(r"([0-9]+(?:\.[0-9]+)?)GHz", label)
        khz = int(round(float(m.group(1)) * 1000000)) if m else 0
        out.append((label, khz, cl.get("size"), cl.get("count") or 0))
    return out


def is_autogen(path):
    try:
        with open(path, "r", encoding="utf-8") as f:
            first = f.readline()
        return first.startswith("# 自动生成")
    except FileNotFoundError:
        return True   # 不存在 = 可以写


def emit(code, chip, clusters, aliases):
    path = os.path.join(OUT_DIR, code + ".toml")
    if not is_autogen(path):
        print("  跳过手写 profile:", os.path.basename(path))
        return None, None
    lbl = " / ".join(c[0] for c in clusters if c[0])
    lines = []
    lines.append("# 自动生成：socpk.com /api/chips（%s）" % chip.get("name"))
    lines.append("# 簇（socpk 标称）：%s" % lbl)
    lines.append("# 甜点档只用百分比：中间/性能簇上限 72%、prime 簇下限 40%（依据 8E5 限频模块实测）")
    lines.append("[soc]")
    lines.append('soc = "%s"' % code)
    lines.append("aliases = [%s]" % ", ".join('"%s"' % a for a in aliases))
    lines.append("")
    lines.append("[cluster.mid]")
    lines.append("soft_limit_pct = 72")
    lines.append("")
    lines.append("[cluster.prime]")
    lines.append("floor_pct = 40")
    lines.append("")
    return path, "\n".join(lines)


def main():
    data = fetch(sys.argv[1] if len(sys.argv) > 1 else None)
    os.makedirs(OUT_DIR, exist_ok=True)
    written = 0
    for brand in data.get("brands", []):
        if brand.get("brand") not in BRANDS:
            continue
        for chip in brand.get("chips", []):
            meta = chip.get("meta") or {}
            if meta.get("tier") not in TIERS:
                continue
            year = meta.get("year") or 0
            try:
                year = int(str(year)[:4])
            except Exception:
                year = 0
            if year and year < MIN_YEAR:
                continue
            code = norm_code(meta.get("codenames"))
            if not code:
                continue
            clusters = cluster_freqs(meta)
            aliases = [code] + PLATFORM_ALIAS.get(code, [])
            path, text = emit(code, chip, clusters, aliases)
            if path is None:
                continue
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
            written += 1
    # 通用兜底：没有匹配到任何 SoC 时用这套百分比
    dflt = os.path.join(OUT_DIR, "default.toml")
    with open(dflt, "w", encoding="utf-8") as f:
        f.write("[soc]\n"
                "soc = \"default\"\n"
                "aliases = []\n\n"
                "# 通用甜点档（不绑机型）：中间/性能簇上限 72%、prime 簇下限 40%\n"
                "[cluster.mid]\nsoft_limit_pct = 72\n\n"
                "[cluster.prime]\nfloor_pct = 40\n")
    print("生成 %d 个 profile + default.toml -> %s" % (written, os.path.abspath(OUT_DIR)))


if __name__ == "__main__":
    main()
