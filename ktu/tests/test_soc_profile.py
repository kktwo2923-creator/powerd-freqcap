#!/usr/bin/env python3
"""Regression tests for the standalone POSIX SoC profile fragment.

With no argument this runs a small deterministic smoke test.  With an adapt
configuration directory it checks every table and both preset modes against
preset_sav_* and preset_bal_* in that directory.
"""
from pathlib import Path
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "app_api" / "soc-profile.sh"
MODES = ("save", "balanced")
COLUMNS = ("big", "mid2", "mid", "little", "gpu")


def shq(value):
    """Small POSIX-shell single-quote helper; avoids a runtime dependency."""
    return "'" + value.replace("'", "'" + chr(34) + "'" + chr(34) + "'") + "'"


def fail(message: str) -> None:
    raise AssertionError(message)


def parse_reference(directory: Path):
    """Read the two preset rows from every reference .conf file."""
    if not directory.is_dir():
        fail(f"reference directory does not exist: {directory}")
    files = sorted(p for p in directory.glob("*.conf") if p.name != "_TEMPLATE.conf")
    if not files:
        fail(f"no .conf files in reference directory: {directory}")

    result: dict[str, dict[str, tuple[int, ...]]] = {}
    for path in files:
        values: dict[str, dict[str, int]] = {
            "save": {},
            "balanced": {},
        }
        for line in path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, value = line.split("=", 1)
            for mode, prefix in (("save", "preset_sav_"), ("balanced", "preset_bal_")):
                if key.startswith(prefix):
                    cluster = key[len(prefix):]
                    if cluster in COLUMNS and value.isdigit():
                        values[mode][cluster] = int(value)
        rows: dict[str, tuple[int, ...]] = {}
        stem = path.stem
        for mode in MODES:
            rows[mode] = tuple(values[mode].get(cluster, 0) for cluster in COLUMNS)
        result[stem] = rows
    return result


def run_shell(raw, cores, mode, board="", missing=False):
    """Source the fragment, mock getprop, and replace its core counter."""
    if not isinstance(mode, str):
        fail(f"bad test mode: {mode}")
    shell = shutil.which("sh") or "/system/bin/sh"
    # The values are quoted as shell literals; no production environment
    # variable is used to provide a model.  getprop is deliberately mocked.
    raw_q = shq(raw)
    board_q = shq(board)
    script_q = shq(str(SCRIPT))
    model_case = "ro.soc.model) return 1 ;;" if missing else "ro.soc.model) printf '%s\\n' " + raw_q + " ;;"
    command = f"""\
. {script_q}
getprop() {{
    case "$1" in
        {model_case}
        ro.board.platform) printf '%s\\n' {board_q} ;;
        *) return 0 ;;
    esac
}}
ktu_soc_core_count() {{ printf '%s\\n' {cores}; }}
ktu_soc_profile {shq(mode)}
"""
    returncode = subprocess.run(
        [shell, "-c", command],
        cwd=str(ROOT),
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )
    return returncode.returncode, returncode.stdout, returncode.stderr


def profile_raw(stem: str) -> str:
    if stem == "_generic":
        return "UNKNOWN_SOC_9999"
    if stem == "gs301":
        return "GS301"
    if stem == "o1_asic":
        return "O1_ASIC"
    if stem == "sm8750_7core":
        return "SM8750"
    return stem.upper()


def check_row(stem: str, mode: str, expected: tuple[int, ...], cores: int) -> None:
    code, stdout, stderr = run_shell(profile_raw(stem), cores, mode)
    actual = stdout.strip()
    wanted = "{} {}".format(stem, " ".join(str(value) for value in expected))
    if code != 0 or actual != wanted:
        fail(
            f"{stem}/{mode}: expected {wanted!r}, got {actual!r}; "
            f"exit={code}, stderr={stderr!r}"
        )
    fields = actual.split(" ")
    if len(fields) != 6:
        fail(f"{stem}/{mode}: output is not six space-separated fields: {actual!r}")


def run_full(reference: Path) -> int:
    tables = parse_reference(reference)
    if "_generic" not in tables:
        fail("reference directory must contain _generic.conf")
    # One comparison is made for each reference table and each mode.  Seven
    # cores specifically selects the SM8750 variant; eight selects the normal
    # SM8750 table.
    for stem, rows in tables.items():
        for mode in MODES:
            cores = 7 if stem == "sm8750_7core" else 8
            check_row(stem, mode, rows[mode], cores)

    # Unknown explicit ro.soc.model is authoritative and cannot be replaced by
    # a board alias.  Empty model, in contrast, permits the board fallback.
    code, stdout, stderr = run_shell("UNKNOWN_EXPLICIT", 8, "save", board="SUN")
    if code != 0 or stdout.strip() != "_generic 62 67 70 80 49":
        fail(f"explicit unknown model was aliased: {stdout!r} / {stderr!r}")
    code, stdout, stderr = run_shell("", 8, "save", board="SUN")
    if code != 0 or stdout.strip() != "sm8750 45 0 0 57 36":
        fail(f"missing model did not use board alias: {stdout!r} / {stderr!r}")

    code, stdout, stderr = run_shell("", 8, "balanced", board="CANOE", missing=True)
    if code or not stdout.startswith('sm8850 '):
        fail(f"missing property failure: {stdout!r} / {stderr!r}")

    # Lowercase and common suffixes are accepted; the two special aliases are
    # also checked independently of the reference-table loop.
    for raw, expected_id in (
        ("sm8850p", "sm8850"),
        ("CANOE", "sm8850"),
        ("sun", "sm8750"),
        ("MT6895A", "mt6895"),
        ("XRING O1", "o1_asic"),
        ("GS", "gs301"),
    ):
        code, stdout, stderr = run_shell(raw, 8, "balanced")
        if code != 0 or not stdout.startswith(expected_id + " "):
            fail(f"alias {raw!r}: got {stdout!r} / {stderr!r}")

    # Explicit unknown tokens and near-miss aliases stay generic; a later
    # concrete SoC token wins over an earlier alias in the same property.
    for raw, expected_id in (
        ("SM8350AC", "_generic"),
        ("SM8350-AC", "_generic"),
        ("SM9999 SUN", "_generic"),
        ("SM8850NOTREAL", "_generic"),
        ("SM8250AB", "sm8250"),
        ("SM9999 SM8750", "_generic"),
        ("GS UNKNOWN", "_generic"),
        ("O1 UNKNOWN", "_generic"),
        ("SUN SM8850", "sm8850"),
    ):
        code, stdout, stderr = run_shell(raw, 8, "save")
        if code != 0 or not stdout.startswith(expected_id + " "):
            fail(f"priority/strict token {raw!r}: got {stdout!r} / {stderr!r}")

    # Invalid input must fail and must not print a profile row.
    code, stdout, _ = run_shell("SM8850", 8, "invalid")
    if code == 0 or stdout:
        fail(f"invalid mode did not fail cleanly: exit={code}, stdout={stdout!r}")

    print(f"PASS: {len(tables)} reference tables × {len(MODES)} modes; aliases, priority, cores and invalid input")
    return 0


def run_smoke() -> int:
    # Deterministic smoke test: no real device property is required.
    check_row("sm8850", "save", (46, 0, 0, 55, 35), 8)
    check_row("sm8850", "balanced", (58, 0, 0, 68, 42), 8)
    print("PASS: standalone SoC profile smoke test")
    return 0


def main(argv: list[str]) -> int:
    if not SCRIPT.is_file():
        fail(f"missing fragment: {SCRIPT}")
    if len(argv) > 2:
        print(f"usage: {argv[0]} [adapt-directory]", file=sys.stderr)
        return 2
    if len(argv) == 2:
        return run_full(Path(argv[1]).resolve())
    return run_smoke()


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv))
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
