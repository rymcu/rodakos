"""Local ESP-IDF 6.0.2 environment detector, subprocess build manager, and artifact analyzer."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import threading
import time
from typing import Any

from . import model, product_io

REPO_ROOT = Path(__file__).resolve().parents[2]
BASELINE_IDF_VERSION = "6.0.2"
NINJA_PROGRESS_RE = re.compile(r"^\[(\d+)/(\d+)\]\s+(.*)$")
STEP_BANNER_RE = re.compile(r"^\[(\d)/(?:4|5)\]\s+(.*)$")
SERIAL_PORT_RE = re.compile(r"^(COM\d{1,3}|/dev/(?:tty|cu)[A-Za-z0-9._-]+)$", re.IGNORECASE)
VALID_FLASH_MODES = ("PreserveNvs", "AppOnly", "SignedBundle", "EraseAll", "VerifyOnly")


def _parse_idf_cmake_version(idf_path: Path) -> str | None:
    ver_cmake = idf_path / "tools" / "cmake" / "version.cmake"
    if not ver_cmake.is_file():
        return None
    text = ver_cmake.read_text(encoding="utf-8", errors="ignore")
    parts: list[str] = []
    for token in ("MAJOR", "MINOR", "PATCH"):
        match = re.search(rf"set\(IDF_VERSION_{token}\s+(\d+)\)", text)
        if not match:
            return None
        parts.append(match.group(1))
    return ".".join(parts)


def detect_idf_environment(repo_root: Path = REPO_ROOT) -> dict[str, Any]:
    """Scan local Windows/Linux ESP-IDF installations without mutating process state."""
    found: list[dict[str, Any]] = []
    seen_paths: set[str] = set()

    eim_json = Path("C:/Espressif/tools/eim_idf.json")
    if eim_json.is_file():
        try:
            data = json.loads(eim_json.read_text(encoding="utf-8"))
            selected_id = data.get("idfSelectedId")
            for item in data.get("idfInstalled", []):
                raw_path = Path(str(item.get("path", "")))
                if not raw_path.is_dir():
                    continue
                norm = str(raw_path.resolve())
                if norm in seen_paths:
                    continue
                seen_paths.add(norm)
                ver = _parse_idf_cmake_version(raw_path) or str(item.get("name", "")).lstrip("v")
                found.append(
                    {
                        "version": ver,
                        "tag": f"v{ver}" if not ver.startswith("v") else ver,
                        "path": norm,
                        "source": "eim",
                        "selected_by_eim": item.get("id") == selected_id,
                        "is_baseline": ver == BASELINE_IDF_VERSION,
                    }
                )
        except (OSError, ValueError):
            pass

    candidate_roots = [
        Path("C:/esp"),
        Path("D:/esp"),
        Path.home() / "esp",
    ]
    for root in candidate_roots:
        if not root.is_dir():
            continue
        for child in sorted(root.iterdir(), reverse=True):
            idf_dir = child / "esp-idf" if (child / "esp-idf").is_dir() else child
            if not (idf_dir / "tools" / "idf.py").is_file():
                continue
            norm = str(idf_dir.resolve())
            if norm in seen_paths:
                continue
            seen_paths.add(norm)
            ver = _parse_idf_cmake_version(idf_dir) or child.name.lstrip("v")
            found.append(
                {
                    "version": ver,
                    "tag": f"v{ver}" if not ver.startswith("v") else ver,
                    "path": norm,
                    "source": f"scan:{root.as_posix()}",
                    "selected_by_eim": False,
                    "is_baseline": ver == BASELINE_IDF_VERSION,
                }
            )

    env_idf = os.environ.get("IDF_PATH")
    if env_idf and Path(env_idf).is_dir():
        idf_dir = Path(env_idf).resolve()
        norm = str(idf_dir)
        if norm not in seen_paths:
            seen_paths.add(norm)
            ver = _parse_idf_cmake_version(idf_dir) or "unknown"
            found.append(
                {
                    "version": ver,
                    "tag": f"v{ver}",
                    "path": norm,
                    "source": "env:IDF_PATH",
                    "selected_by_eim": False,
                    "is_baseline": ver == BASELINE_IDF_VERSION,
                }
            )

    baseline_entry = next((item for item in found if item["is_baseline"]), None)
    ps_exe = (
        (shutil.which("powershell.exe") or shutil.which("powershell") or shutil.which("pwsh"))
        if os.name == "nt"
        else shutil.which("pwsh")
    )
    return {
        "required_version": BASELINE_IDF_VERSION,
        "ready": baseline_entry is not None and ps_exe is not None,
        "baseline_path": baseline_entry["path"] if baseline_entry else None,
        "powershell_path": ps_exe,
        "activator_exists": (repo_root / "activate_idf.ps1").is_file(),
        "installations": found,
    }


def _ps_quote(value: str) -> str:
    """Single-quote a string literal safely for PowerShell 5.1."""
    return "'" + value.replace("'", "''") + "'"


def _port_sort_key(port_name: str) -> tuple[int, int, str]:
    upper = port_name.upper()
    if upper.startswith("COM") and upper[3:].isdigit():
        return (0, int(upper[3:]), upper)
    return (1, 0, upper)


def _find_idf_venv_python() -> Path | None:
    candidates = [
        Path("C:/Espressif/tools/python/v6.0.2/venv/Scripts/python.exe"),
        Path("C:/Espressif/python_env/idf6.0_py3.12_env/Scripts/python.exe"),
    ]
    idf_tools = os.environ.get("IDF_TOOLS_PATH")
    if idf_tools:
        candidates.insert(0, Path(idf_tools) / "python" / "v6.0.2" / "venv" / "Scripts" / "python.exe")
    for cand in candidates:
        if cand.is_file():
            return cand
    return None


def list_serial_ports(repo_root: Path = REPO_ROOT) -> dict[str, Any]:
    """Enumerate local serial ports without opening or toggling DTR/RTS lines."""
    ports: list[dict[str, Any]] = []
    source = "none"

    try:
        from serial.tools import list_ports  # type: ignore[import-not-found]

        for info in list_ports.comports():
            ports.append(
                {
                    "port": str(info.device),
                    "description": str(info.description or info.device),
                    "manufacturer": str(info.manufacturer or ""),
                    "vid": f"0x{info.vid:04X}" if info.vid is not None else None,
                    "pid": f"0x{info.pid:04X}" if info.pid is not None else None,
                    "is_usb": info.vid is not None,
                }
            )
        source = "pyserial"
    except ImportError:
        venv_py = _find_idf_venv_python()
        if venv_py is not None:
            probe_code = (
                "import json\n"
                "from serial.tools import list_ports\n"
                "out = []\n"
                "for p in list_ports.comports():\n"
                "    out.append({\n"
                "        'port': str(p.device),\n"
                "        'description': str(p.description or p.device),\n"
                "        'manufacturer': str(p.manufacturer or ''),\n"
                "        'vid': f'0x{p.vid:04X}' if p.vid is not None else None,\n"
                "        'pid': f'0x{p.pid:04X}' if p.pid is not None else None,\n"
                "        'is_usb': p.vid is not None,\n"
                "    })\n"
                "print(json.dumps(out))\n"
            )
            try:
                res = subprocess.run(
                    [str(venv_py), "-c", probe_code],
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    timeout=3.0,
                    check=False,
                )
                if res.returncode == 0 and res.stdout.strip():
                    parsed = json.loads(res.stdout.strip())
                    if isinstance(parsed, list):
                        ports = parsed
                        source = "idf-venv-pyserial"
            except (OSError, ValueError, subprocess.TimeoutExpired):
                pass

    if source == "none":
        if os.name == "nt":
            ps_exe = shutil.which("powershell.exe") or shutil.which("pwsh")
            if ps_exe:
                try:
                    res = subprocess.run(
                        [
                            ps_exe,
                            "-NoProfile",
                            "-NonInteractive",
                            "-Command",
                            "[System.IO.Ports.SerialPort]::GetPortNames() | ConvertTo-Json -Compress",
                        ],
                        capture_output=True,
                        text=True,
                        encoding="utf-8",
                        timeout=3.0,
                        check=False,
                    )
                    raw = res.stdout.strip()
                    if res.returncode == 0 and raw:
                        names = json.loads(raw)
                        if isinstance(names, str):
                            names = [names]
                        if isinstance(names, list):
                            ports = [
                                {
                                    "port": str(n),
                                    "description": str(n),
                                    "manufacturer": "",
                                    "vid": None,
                                    "pid": None,
                                    "is_usb": False,
                                }
                                for n in names
                                if n
                            ]
                    source = "dotnet-serialport"
                except (OSError, ValueError, subprocess.TimeoutExpired):
                    pass
        else:
            dev_root = Path("/dev")
            if dev_root.is_dir():
                for pattern in ("ttyUSB*", "ttyACM*", "cu.usb*"):
                    for dev in sorted(dev_root.glob(pattern)):
                        ports.append(
                            {
                                "port": dev.as_posix(),
                                "description": dev.name,
                                "manufacturer": "",
                                "vid": None,
                                "pid": None,
                                "is_usb": True,
                            }
                        )
                source = "devfs"

    dedup: dict[str, dict[str, Any]] = {}
    for item in ports:
        pname = str(item.get("port", "")).strip()
        if pname and SERIAL_PORT_RE.match(pname):
            dedup[pname.upper()] = {**item, "port": pname}
    ordered = sorted(dedup.values(), key=lambda x: _port_sort_key(x["port"]))
    return {
        "source": source,
        "count": len(ordered),
        "ports": ordered,
    }


def resolve_evaluation_build_dir(
    evaluation: dict[str, Any],
    repo_root: Path = REPO_ROOT,
    *,
    prefer_existing_bin: bool = False,
) -> Path:
    """Resolve the target build directory for a recipe evaluation."""
    resolved_root = repo_root.resolve()
    mode = evaluation["mode"]
    if mode == "product":
        return (resolved_root / "build" / str(evaluation["product"])).resolve()
    if mode == "ephemeral":
        return (resolved_root / "build" / f"studio_{evaluation['product']}").resolve()

    board_name = str(evaluation["board"]["board"])
    iso_dir = (resolved_root / "build" / board_name).resolve()
    if not prefer_existing_bin or (iso_dir / "rodakos.bin").is_file():
        return iso_dir

    root_build = (resolved_root / "build").resolve()
    sel_cmake = root_build / "rodakos_selected_board.cmake"
    if (root_build / "rodakos.bin").is_file() and sel_cmake.is_file():
        try:
            sel_text = sel_cmake.read_text(encoding="utf-8", errors="ignore")
            board_match = re.search(r'RODAKOS_BOARD\s+"([^"]+)"', sel_text)
            prod_match = re.search(r'RODAKOS_PRODUCT\s+"([^"]*)"', sel_text)
            if (
                board_match
                and board_match.group(1) == board_name
                and (not prod_match or not prod_match.group(1))
            ):
                return root_build
        except OSError:
            pass
    return iso_dir


def validate_flash_options(
    flash_options: dict[str, Any] | None,
    *,
    is_recovery_layout: bool,
) -> dict[str, Any]:
    """Validate and normalize serial port & safe flash options."""
    if not isinstance(flash_options, dict):
        raise ValueError("Missing 'flash_options' object for flash action")
    port = str(flash_options.get("port", "")).strip()
    if not port or not SERIAL_PORT_RE.match(port):
        raise ValueError(
            f"Invalid serial port {port!r}; expected COM<n> (e.g. COM6, COM8) or /dev/ttyUSB0"
        )
    flash_mode = str(flash_options.get("flash_mode", "PreserveNvs")).strip() or "PreserveNvs"
    if flash_mode not in VALID_FLASH_MODES:
        raise ValueError(
            f"Unsupported flash_mode {flash_mode!r}; expected one of {', '.join(VALID_FLASH_MODES)}"
        )
    if flash_mode == "SignedBundle" and not is_recovery_layout:
        raise ValueError(
            "SignedBundle mode is only applicable to the 16 MiB immutable Recovery layout (BigSmart); "
            "use PreserveNvs, AppOnly, VerifyOnly, or EraseAll for Direct A/B targets."
        )
    if flash_mode == "EraseAll" and not bool(flash_options.get("erase_confirmed", False)):
        raise ValueError("EraseAll requires explicit erase_confirmed=true confirmation")

    verify_boot = bool(flash_options.get("verify_boot", True))
    try:
        capture_seconds = int(flash_options.get("capture_seconds", 40))
    except (TypeError, ValueError):
        capture_seconds = 40
    capture_seconds = max(10, min(120, capture_seconds))

    return {
        "port": port,
        "flash_mode": flash_mode,
        "verify_boot": verify_boot and flash_mode != "VerifyOnly",
        "capture_seconds": capture_seconds,
        "erase_confirmed": bool(flash_options.get("erase_confirmed", False)),
    }


def _recipe_digest(evaluation: dict[str, Any]) -> str:
    preview = evaluation["preview"]
    recipe = {
        "mode": evaluation["mode"],
        "module": evaluation["module_spec"],
        "stage_b": evaluation["stage_b"],
        "manifest": preview["manifest_object"],
        "defaults": preview["sdkconfig_defaults_user"],
        "amend": preview["amend_files"],
        "partition": evaluation["budget"]["partition_file"],
    }
    return hashlib.sha256(json.dumps(recipe, sort_keys=True).encode()).hexdigest()


def record_build_recipe(build_dir: Path, evaluation: dict[str, Any], image_sha256: str) -> None:
    stamp = build_dir / "studio_build.json"
    pending = stamp.with_suffix(".tmp")
    pending.write_text(json.dumps({
        "recipe": _recipe_digest(evaluation),
        "sha256": image_sha256,
    }), encoding="utf-8")
    pending.replace(stamp)


def inspect_build_artifacts(
    build_dir: Path,
    evaluation: dict[str, Any],
    repo_root: Path = REPO_ROOT,
) -> dict[str, Any]:
    """Inspect compiled firmware binaries and resolved project_description.json in build_dir."""
    bin_path = build_dir / "rodakos.bin"
    elf_path = build_dir / "rodakos.elf"
    bootloader_path = build_dir / "bootloader" / "bootloader.bin"
    part_bin_path = build_dir / "partition_table" / "partition-table.bin"
    proj_desc_path = build_dir / "project_description.json"

    try:
        build_rel = build_dir.resolve().relative_to(repo_root.resolve()).as_posix()
    except ValueError:
        build_rel = build_dir.as_posix()

    slot_capacity = int(evaluation["budget"]["slot_capacity_bytes"])
    slot_name = str(evaluation["budget"]["slot_name"])
    partition_file = str(evaluation["budget"]["partition_file"])

    artifact: dict[str, Any] = {
        "build_dir": build_rel,
        "bin_exists": bin_path.is_file(),
        "recipe_matches": False,
        "elf_exists": elf_path.is_file(),
        "bootloader_exists": bootloader_path.is_file(),
        "partition_table_exists": part_bin_path.is_file(),
        "slot_name": slot_name,
        "slot_capacity_bytes": slot_capacity,
        "partition_file": partition_file,
    }

    if bin_path.is_file():
        size_bytes = bin_path.stat().st_size
        sha256 = hashlib.sha256(bin_path.read_bytes()).hexdigest()
        try:
            stamp = json.loads((build_dir / "studio_build.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            stamp = None
        artifact["recipe_matches"] = stamp == {
            "recipe": _recipe_digest(evaluation),
            "sha256": sha256,
        }
        artifact["image_modified"] = bin_path.stat().st_mtime
        remaining = slot_capacity - size_bytes
        pct = round((size_bytes / slot_capacity) * 100.0, 2) if slot_capacity > 0 else 0.0
        artifact.update(
            {
                "bin_path": f"{build_rel}/rodakos.bin",
                "image_size_bytes": size_bytes,
                "remaining_bytes": remaining,
                "slot_usage_percent": pct,
                "fits_slot": remaining >= 0,
                "sha256": sha256,
            }
        )

    if proj_desc_path.is_file():
        try:
            desc = json.loads(proj_desc_path.read_text(encoding="utf-8"))
            comps = sorted(c for c in desc.get("build_components", []) if c)
            rodakos_comps = [
                c
                for c in comps
                if c.startswith(("rodakos_", "rodak_")) or c in ("esp_peer", "quirc", "gen_bmgr_codes")
            ]
            managed_comps = [c for c in comps if "__" in c]
            artifact.update(
                {
                    "project_version": desc.get("project_version", ""),
                    "idf_ver": desc.get("idf_ver", ""),
                    "target": desc.get("target", ""),
                    "build_components_count": len(comps),
                    "rodakos_build_components": rodakos_comps,
                    "managed_build_components": managed_comps,
                }
            )
        except (OSError, ValueError):
            pass

    is_recovery_layout = partition_file == "partitions_16m.csv"
    artifact["has_recovery_slot"] = is_recovery_layout
    if is_recovery_layout:
        artifact["supported_flash_modes"] = [
            "PreserveNvs",
            "AppOnly",
            "SignedBundle",
            "VerifyOnly",
            "EraseAll",
        ]
        artifact["flash_guidance"] = {
            "layout": "16 MiB Immutable Recovery + SD Staging (partitions_16m.csv)",
            "warning": (
                "切勿对 BigSmart 运行 ESP-IDF 默认提示的 '0x20000 rodakos.bin' "
                "(Do NOT run root 'idf.py flash' or 'idf.py app-flash') — "
                "0x20000 是 2.5 MiB 不可变 Recovery 分区，主应用必须刷入 0x2a0000 (app/ota_0)！"
            ),
            "commands": [
                (
                    "# 1. 推荐开发态：保留 0x9000 NVS 与 0x20000 Recovery，仅增量写入 0xf000 + 0x2a0000 并核验启动：\n"
                    f".\\flash_rodakos.ps1 -BuildDir {build_rel} -Port COM6 -Mode PreserveNvs -VerifyBoot"
                ),
                (
                    "# 2. 开发密钥签名 OTA 打包 + flash_and_test.ps1 守卫增量刷写（保留 NVS 与 OTA 日志）：\n"
                    f".\\flash_rodakos.ps1 -BuildDir {build_rel} -Port COM6 -Mode SignedBundle -DevelopmentPackage"
                ),
                (
                    "# 3. 首次 16 MiB 分区迁移（自动备份 NVS 后整片擦除，写入签名 Recovery + 主应用）：\n"
                    f".\\flash_rodakos.ps1 -BuildDir {build_rel} -Port COM6 -Mode SignedBundle -Erase -DevelopmentPackage"
                ),
            ],
        }
    else:
        flash_mb = int(evaluation.get("module_spec", {}).get("flash_mb", 4))
        artifact["supported_flash_modes"] = [
            "PreserveNvs",
            "AppOnly",
            "VerifyOnly",
            "EraseAll",
        ]
        artifact["flash_guidance"] = {
            "layout": f"{flash_mb} MiB Direct A/B OTA ({partition_file})",
            "warning": (
                "智能增量刷写会先只读校验板端 Bootloader 与分区表：一致时仅快速写入 ota_0，"
                "变更时同步引导与分区表并跳过 0x9000 NVS，配网与云端绑定凭据完整保留。"
            ),
            "commands": [
                (
                    "# 1. 推荐默认：保留 0x9000 NVS 智能增量刷写 + 冷启动健康核验：\n"
                    f".\\flash_rodakos.ps1 -BuildDir {build_rel} -Port COM8 -Mode PreserveNvs -VerifyBoot"
                ),
                (
                    "# 2. 极速仅刷应用槽（严格要求引导与分区表未变，仅写 otadata + ota_0）：\n"
                    f".\\flash_rodakos.ps1 -BuildDir {build_rel} -Port COM8 -Mode AppOnly -VerifyBoot"
                ),
                (
                    "# 3. 整片擦除首次迁移（擦除前自动备份板端 0x9000 NVS 到 build/device-backup/）：\n"
                    f".\\flash_rodakos.ps1 -BuildDir {build_rel} -Port COM8 -Erase -VerifyBoot"
                ),
            ],
        }

    return artifact


class BuildManager:
    """Single-flight local build orchestrator with streaming log buffer and cancellation."""

    def __init__(self, repo_root: Path = REPO_ROOT) -> None:
        self.repo_root = repo_root.resolve()
        self._lock = threading.Lock()
        self._cond = threading.Condition(self._lock)
        self._proc: subprocess.Popen[str] | None = None
        self._job_id = 0
        self._state = "idle"  # idle | running | succeeded | failed | cancelled
        self._action = ""
        self._target_label = ""
        self._started_at = 0.0
        self._ended_at = 0.0
        self._return_code: int | None = None
        self._progress_current = 0
        self._progress_total = 0
        self._progress_stage = ""
        self._logs: list[dict[str, Any]] = []
        self._artifact: dict[str, Any] | None = None
        self._last_evaluation: dict[str, Any] | None = None

    def _append_log_locked(self, stream: str, text: str) -> None:
        seq = len(self._logs) + 1
        entry = {
            "seq": seq,
            "ts": round(time.time(), 3),
            "stream": stream,
            "line": text,
        }
        self._logs.append(entry)
        ninja_match = NINJA_PROGRESS_RE.match(text.strip())
        if ninja_match:
            self._progress_current = int(ninja_match.group(1))
            self._progress_total = int(ninja_match.group(2))
            self._progress_stage = ninja_match.group(3)[:100]
        else:
            step_match = STEP_BANNER_RE.match(text.strip())
            if step_match:
                self._progress_stage = f"[{step_match.group(1)}/5] {step_match.group(2)}"
        self._cond.notify_all()

    def _append_log(self, stream: str, text: str) -> None:
        with self._lock:
            self._append_log_locked(stream, text)

    def get_status(self, since_seq: int = 0) -> dict[str, Any]:
        with self._lock:
            now = time.time()
            elapsed = (
                (self._ended_at - self._started_at)
                if self._ended_at > 0
                else ((now - self._started_at) if self._started_at > 0 else 0.0)
            )
            new_logs = [item for item in self._logs if item["seq"] > since_seq]
            return {
                "job_id": self._job_id,
                "state": self._state,
                "action": self._action,
                "target": self._target_label,
                "elapsed_seconds": round(max(0.0, elapsed), 1),
                "return_code": self._return_code,
                "progress": {
                    "current": self._progress_current,
                    "total": self._progress_total,
                    "stage": self._progress_stage,
                },
                "log_count": len(self._logs),
                "logs": new_logs,
                "artifact": self._artifact,
            }

    def wait_for_updates(self, since_seq: int, timeout: float = 15.0) -> dict[str, Any]:
        with self._cond:
            if len(self._logs) <= since_seq and self._state == "running":
                self._cond.wait(timeout=timeout)
        return self.get_status(since_seq=since_seq)

    def start_job(
        self,
        action: str,
        draft: dict[str, Any],
        flash_options: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        valid_actions = ("validate", "configure", "build", "flash", "build_and_flash")
        if action not in valid_actions:
            raise ValueError(
                f"Unsupported action {action!r}; expected {', '.join(valid_actions)}"
            )

        evaluation = model.evaluate_recipe(draft, repo_root=self.repo_root)
        if not evaluation["valid"]:
            messages = "; ".join(f"[{e['stage']}] {e['message']}" for e in evaluation["errors"])
            raise ValueError(f"Cannot start {action}: {messages}")

        is_recovery_layout = str(evaluation["budget"]["partition_file"]) == "partitions_16m.csv"
        normalized_flash: dict[str, Any] | None = None
        if action in ("flash", "build_and_flash"):
            normalized_flash = validate_flash_options(
                flash_options, is_recovery_layout=is_recovery_layout
            )
            if action == "flash":
                existing_build_dir = resolve_evaluation_build_dir(
                    evaluation, repo_root=self.repo_root, prefer_existing_bin=True
                )
                artifact = inspect_build_artifacts(existing_build_dir, evaluation, self.repo_root)
                if not artifact["bin_exists"]:
                    raise ValueError(
                        f"尚未找到编译产物 {(existing_build_dir / 'rodakos.bin').relative_to(self.repo_root).as_posix()}；"
                        "请先点击「编译固件」或「编译并烧录」。"
                    )
                assert flash_options is not None
                if flash_options.get("expected_sha256", artifact["sha256"]) != artifact["sha256"]:
                    raise ValueError("镜像已被替换，请重新核对固件。")
                if (
                    not artifact["recipe_matches"]
                    and normalized_flash["flash_mode"] != "VerifyOnly"
                    and flash_options.get("history_sha256") != artifact["sha256"]
                ):
                    raise ValueError("配置已变化或镜像来源未知，请重新编译或明确选择历史镜像。")
                normalized_flash["image_sha256"] = artifact["sha256"]

        idf_env = detect_idf_environment(self.repo_root)
        if not idf_env["powershell_path"]:
            raise RuntimeError("PowerShell was not found on PATH; cannot run project build scripts.")
        if action in ("configure", "build", "flash", "build_and_flash") and not idf_env["baseline_path"]:
            raise RuntimeError(
                f"ESP-IDF v{BASELINE_IDF_VERSION} was not detected on this host. "
                "Install v6.0.2 so activate_idf.ps1 can activate the required toolchain."
            )

        with self._lock:
            if self._state == "running":
                raise RuntimeError(
                    f"Another job (#{self._job_id}: {self._target_label}) is already running. "
                    "RodakOS serializes local build and serial flash jobs for safety."
                )
            self._job_id += 1
            job_id = self._job_id
            self._state = "running"
            self._action = action
            mode = evaluation["mode"]
            base_label = (
                evaluation["board"]["board"]
                if mode == "board"
                else f"{evaluation['product']} [{evaluation['board']['board']}]"
            )
            self._target_label = (
                f"{base_label} -> {normalized_flash['port']} ({normalized_flash['flash_mode']})"
                if normalized_flash
                else base_label
            )
            self._started_at = time.time()
            self._ended_at = 0.0
            self._return_code = None
            self._progress_current = 0
            self._progress_total = 0
            self._progress_stage = f"Preparing {action}..."
            self._logs = []
            self._artifact = None
            self._last_evaluation = evaluation

        worker = threading.Thread(
            target=self._run_job_thread,
            args=(
                job_id,
                action,
                draft,
                evaluation,
                str(idf_env["powershell_path"]),
                normalized_flash,
            ),
            daemon=True,
        )
        worker.start()
        return self.get_status()

    def cancel_job(self) -> dict[str, Any]:
        with self._lock:
            proc = self._proc
            if self._state != "running" or proc is None:
                return self.get_status()
            self._state = "cancelled"
            self._ended_at = time.time()
            self._progress_stage = "Cancelling build process tree..."
            self._append_log_locked("system", "⚠️ Cancelling active build process tree...")

        try:
            if os.name == "nt":
                subprocess.run(
                    ["taskkill", "/PID", str(proc.pid), "/T", "/F"],
                    capture_output=True,
                    text=True,
                    check=False,
                )
            else:
                proc.terminate()
        except OSError:
            pass
        return self.get_status()

    def _build_flash_invocation_lines(
        self,
        build_dir: Path,
        flash_opts: dict[str, Any],
        *,
        is_recovery_layout: bool,
    ) -> list[str]:
        port = flash_opts["port"]
        fmode = flash_opts["flash_mode"]
        verify_boot = flash_opts["verify_boot"]
        cap_sec = flash_opts["capture_seconds"]
        bdir_str = str(build_dir.resolve())

        parts = [
            ".\\flash_rodakos.ps1",
            f"-BuildDir {_ps_quote(bdir_str)}",
            f"-Port {_ps_quote(port)}",
        ]
        if fmode == "EraseAll" and is_recovery_layout:
            # Never leave BigSmart 0x20000 Recovery empty on erase; route through SignedBundle -Erase.
            parts.extend(["-Mode 'SignedBundle'", "-Erase", "-DevelopmentPackage"])
        elif fmode == "SignedBundle":
            parts.extend(["-Mode 'SignedBundle'", "-DevelopmentPackage"])
        else:
            parts.append(f"-Mode {_ps_quote(fmode)}")
            if verify_boot and fmode != "VerifyOnly":
                parts.extend(["-VerifyBoot", f"-CaptureSeconds {cap_sec}"])

        return [
            " ".join(parts),
            "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
        ]

    def _build_powershell_script(
        self,
        action: str,
        draft: dict[str, Any],
        evaluation: dict[str, Any],
        flash_opts: dict[str, Any] | None = None,
    ) -> tuple[str, Path]:
        """Prepare disk inputs (if needed) and build the PowerShell script + resolved build_dir."""
        mode = evaluation["mode"]
        board_name = evaluation["board"]["board"]
        repo_str = str(self.repo_root.resolve())
        is_recovery_layout = str(evaluation["budget"]["partition_file"]) == "partitions_16m.csv"

        preamble = [
            "[Console]::OutputEncoding = [System.Text.Encoding]::UTF8",
            "$OutputEncoding = [System.Text.Encoding]::UTF8",
            "$env:PYTHONUTF8 = '1'",
            "$env:PYTHONIOENCODING = 'utf-8'",
            "$ErrorActionPreference = 'Stop'",
            f"Set-Location -LiteralPath {_ps_quote(repo_str)}",
        ]

        if action == "flash":
            assert flash_opts is not None
            build_dir = resolve_evaluation_build_dir(
                evaluation, repo_root=self.repo_root, prefer_existing_bin=True
            )
            if flash_opts.get("image_sha256"):
                actual = hashlib.sha256((build_dir / "rodakos.bin").read_bytes()).hexdigest()
                if actual != flash_opts["image_sha256"]:
                    raise ValueError("镜像已变化，请重新选择要使用的固件。")
            body = [
                ". .\\activate_idf.ps1 -Version v6.0.2",
                *self._build_flash_invocation_lines(
                    build_dir, flash_opts, is_recovery_layout=is_recovery_layout
                ),
            ]
            return "\n".join(preamble + body), build_dir

        compile_action = "build" if action == "build_and_flash" else action
        flash_tail: list[str] = []

        if mode == "product" and compile_action != "validate":
            saved = product_io.save_declarative_product(draft, repo_root=self.repo_root)
            product_id = saved["product"]
            build_dir = self.repo_root / "build" / product_id
            self._append_log(
                "system",
                f"Saved declarative product '{product_id}' -> {saved['manifest_path']} & {saved['defaults_path']}",
            )
            if compile_action == "configure":
                body = [
                    ". .\\activate_idf.ps1 -Version v6.0.2",
                    ".\\assert_idf6_environment.ps1",
                    f".\\generate_board_config.ps1 -Product {_ps_quote(product_id)}",
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            else:
                body = [
                    ". .\\activate_idf.ps1 -Version v6.0.2",
                    f".\\build_rodakos.ps1 -Product {_ps_quote(product_id)}",
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            if action == "build_and_flash" and flash_opts is not None:
                flash_tail = self._build_flash_invocation_lines(
                    build_dir, flash_opts, is_recovery_layout=is_recovery_layout
                )
            return "\n".join(preamble + body + flash_tail), build_dir

        if mode in ("ephemeral", "product"):
            staged = product_io.stage_ephemeral_recipe(
                draft, repo_root=self.repo_root, validate_product=mode == "product"
            )
            recipe_dir = str(staged["recipe_dir"].resolve())
            build_dir = staged["build_dir"].resolve()
            build_dir_str = str(build_dir)
            sdk_posix = (build_dir / "sdkconfig").as_posix()
            lock_posix = (build_dir / "dependencies.lock").as_posix()
            pj_posix = staged["manifest_path"].resolve().as_posix()
            self._append_log(
                "system",
                f"Staged isolated recipe '{staged['product']}' in {staged['recipe_dir'].relative_to(self.repo_root).as_posix()}",
            )
            if compile_action == "validate":
                body = [
                    (
                        f".\\generate_board_config.ps1 -Product {_ps_quote(recipe_dir)} "
                        f"-BuildDir {_ps_quote(build_dir_str)} -Isolated -ValidateOnly"
                    ),
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            elif compile_action == "configure":
                body = [
                    ". .\\activate_idf.ps1 -Version v6.0.2",
                    ".\\assert_idf6_environment.ps1",
                    (
                        f".\\generate_board_config.ps1 -Product {_ps_quote(recipe_dir)} "
                        f"-BuildDir {_ps_quote(build_dir_str)} -Isolated"
                    ),
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            else:
                body = [
                    ". .\\activate_idf.ps1 -Version v6.0.2",
                    ".\\assert_idf6_environment.ps1",
                    f"if (Test-Path -LiteralPath {_ps_quote(build_dir_str)}) {{ Remove-Item -Recurse -Force -LiteralPath {_ps_quote(build_dir_str)} }}",
                    (
                        f".\\generate_board_config.ps1 -Product {_ps_quote(recipe_dir)} "
                        f"-BuildDir {_ps_quote(build_dir_str)} -Isolated"
                    ),
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                    (
                        f"idf.py -B {_ps_quote(build_dir_str)} "
                        f"-D {_ps_quote('SDKCONFIG=' + sdk_posix)} "
                        f"-D {_ps_quote('RODAKOS_DEPENDENCIES_LOCK=' + lock_posix)} "
                        f"-D {_ps_quote('RODAKOS_PRODUCT_JSON=' + pj_posix)} build"
                    ),
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            if action == "build_and_flash" and flash_opts is not None:
                flash_tail = self._build_flash_invocation_lines(
                    build_dir, flash_opts, is_recovery_layout=is_recovery_layout
                )
            return "\n".join(preamble + body + flash_tail), build_dir

        # Mode == "board"
        build_dir = (self.repo_root / "build" / board_name).resolve()
        build_dir_str = str(build_dir)
        base_sb = model.compute_base_stage_b_defaults(
            evaluation["board"], evaluation["features"], repo_root=self.repo_root
        )
        has_custom_stage_b = any(
            evaluation["stage_b"].get(k) != base_sb.get(k) for k in base_sb
        ) or bool(evaluation.get("module_spec", {}).get("overridden"))

        studio_def_dir = (self.repo_root / "build" / "_studio_defaults" / board_name).resolve()
        studio_def_path = studio_def_dir / "sdkconfig.defaults.studio"
        studio_def_rel = f"build/_studio_defaults/{board_name}/sdkconfig.defaults.studio"
        studio_def_text = evaluation["preview"]["sdkconfig_defaults_user"]

        if compile_action == "validate":
            if has_custom_stage_b:
                body = [
                    f"New-Item -ItemType Directory -Force -Path {_ps_quote(str(studio_def_dir))} | Out-Null",
                    (
                        f"[System.IO.File]::WriteAllText({_ps_quote(str(studio_def_path))}, "
                        f"{_ps_quote(studio_def_text)}, (New-Object System.Text.UTF8Encoding($false)))"
                    ),
                    (
                        f".\\generate_board_config.ps1 -Board {_ps_quote(board_name)} "
                        f"-UserDefaults {_ps_quote(studio_def_rel)} -Isolated -ValidateOnly"
                    ),
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            else:
                body = [
                    f".\\generate_board_config.ps1 -Board {_ps_quote(board_name)} -Isolated -ValidateOnly",
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            return "\n".join(preamble + body), build_dir

        if not has_custom_stage_b:
            sdk_file_str = str(build_dir / "sdkconfig")
            if compile_action == "configure":
                body = [
                    ". .\\activate_idf.ps1 -Version v6.0.2",
                    ".\\assert_idf6_environment.ps1",
                    f"if (Test-Path -LiteralPath {_ps_quote(sdk_file_str)}) {{ Remove-Item -Force -LiteralPath {_ps_quote(sdk_file_str)} }}",
                    f".\\generate_board_config.ps1 -Board {_ps_quote(board_name)} -Isolated",
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            else:
                body = [
                    ". .\\activate_idf.ps1 -Version v6.0.2",
                    f".\\build_rodakos.ps1 -Board {_ps_quote(board_name)} -Isolated",
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            if action == "build_and_flash" and flash_opts is not None:
                flash_tail = self._build_flash_invocation_lines(
                    build_dir, flash_opts, is_recovery_layout=is_recovery_layout
                )
            return "\n".join(preamble + body + flash_tail), build_dir

        # Board mode with custom Stage B Kconfig overrides in isolated build/<board>/
        sdk_file_str = str(build_dir / "sdkconfig")
        sdk_posix = (build_dir / "sdkconfig").as_posix()
        lock_posix = (build_dir / "dependencies.lock").as_posix()
        studio_def_posix = studio_def_path.as_posix()
        board_defaults_list = [
            (self.repo_root / rel).resolve().as_posix()
            for rel in evaluation["board"]["sdkconfig_defaults"]
        ]
        bmgr_def = (self.repo_root / "components/gen_bmgr_codes/board_manager.defaults").resolve().as_posix()
        combined_defaults = ";".join([bmgr_def, *board_defaults_list, studio_def_posix])
        final_idf_step = "reconfigure" if compile_action == "configure" else "build"

        body = [
            ". .\\activate_idf.ps1 -Version v6.0.2",
            ".\\assert_idf6_environment.ps1",
            f"New-Item -ItemType Directory -Force -Path {_ps_quote(str(studio_def_dir))} | Out-Null",
            (
                f"[System.IO.File]::WriteAllText({_ps_quote(str(studio_def_path))}, "
                f"{_ps_quote(studio_def_text)}, (New-Object System.Text.UTF8Encoding($false)))"
            ),
            f"if (Test-Path -LiteralPath {_ps_quote(sdk_file_str)}) {{ Remove-Item -Force -LiteralPath {_ps_quote(sdk_file_str)} }}",
            (
                f".\\generate_board_config.ps1 -Board {_ps_quote(board_name)} "
                f"-BuildDir {_ps_quote(build_dir_str)} "
                f"-UserDefaults {_ps_quote(studio_def_rel)} -Isolated"
            ),
            "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
        ]
        if final_idf_step == "build":
            body.extend(
                [
                    f"$env:SDKCONFIG_DEFAULTS = {_ps_quote(combined_defaults)}",
                    (
                        f"idf.py -B {_ps_quote(build_dir_str)} "
                        f"-D {_ps_quote('SDKCONFIG=' + sdk_posix)} "
                        f"-D {_ps_quote('RODAKOS_DEPENDENCIES_LOCK=' + lock_posix)} "
                        f"build"
                    ),
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            )
            if action == "build_and_flash" and flash_opts is not None:
                flash_tail = self._build_flash_invocation_lines(
                    build_dir, flash_opts, is_recovery_layout=is_recovery_layout
                )
        return "\n".join(preamble + body + flash_tail), build_dir

    def _run_job_thread(
        self,
        job_id: int,
        action: str,
        draft: dict[str, Any],
        evaluation: dict[str, Any],
        ps_exe: str,
        flash_opts: dict[str, Any] | None = None,
    ) -> None:
        root_sdk_path = self.repo_root / "sdkconfig"
        saved_root_sdk = root_sdk_path.read_bytes() if root_sdk_path.is_file() else None
        try:
            self._append_log(
                "system",
                f"▶ Starting RodakOS local {action.upper()} for {self._target_label}...",
            )
            ps_script, build_dir = self._build_powershell_script(
                action, draft, evaluation, flash_opts=flash_opts
            )
            cmd = [
                ps_exe,
                "-NoProfile",
                "-NonInteractive",
                "-ExecutionPolicy",
                "Bypass",
                "-Command",
                ps_script,
            ]
            env = os.environ.copy()
            env["PYTHONUTF8"] = "1"
            env["PYTHONIOENCODING"] = "utf-8"
            if os.name == "nt" and Path(ps_exe).name.lower().startswith("powershell"):
                # If Studio was launched from PowerShell 7 (pwsh), inherited PSModulePath points
                # at PS7-only modules and breaks Windows PowerShell 5.1 module auto-loading.
                sys_root = env.get("SystemRoot") or "C:\\Windows"
                v5_mod = str(Path(sys_root) / "System32" / "WindowsPowerShell" / "v1.0" / "Modules")
                existing_mod = env.get("PSModulePath", "")
                mod_parts = [p for p in existing_mod.split(";") if p and "PowerShell\\7" not in p]
                if v5_mod not in mod_parts:
                    mod_parts.insert(0, v5_mod)
                env["PSModulePath"] = ";".join(mod_parts)

            proc = subprocess.Popen(
                cmd,
                cwd=str(self.repo_root),
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                encoding="utf-8",
                errors="replace",
                bufsize=1,
                env=env,
            )
            with proc:
                with self._lock:
                    if self._job_id == job_id and self._state == "cancelled":
                        proc.terminate()
                        return
                    self._proc = proc

                assert proc.stdout is not None
                for raw_line in proc.stdout:
                    line = raw_line.rstrip("\r\n")
                    self._append_log("stdout", line)

                rc = proc.wait()
            artifact_report: dict[str, Any] | None = None
            if rc == 0 and action in ("configure", "build", "flash", "build_and_flash"):
                artifact_report = inspect_build_artifacts(
                    build_dir, evaluation, repo_root=self.repo_root
                )
                if action in ("build", "build_and_flash") and artifact_report["bin_exists"]:
                    record_build_recipe(build_dir, evaluation, artifact_report["sha256"])
                    artifact_report["recipe_matches"] = True

            with self._lock:
                self._proc = None
                if self._job_id != job_id or self._state == "cancelled":
                    return
                self._return_code = rc
                self._ended_at = time.time()
                self._artifact = artifact_report
                if rc == 0:
                    self._state = "succeeded"
                    self._progress_stage = f"{action.capitalize()} succeeded"
                    if self._progress_total > 0:
                        self._progress_current = self._progress_total
                    self._append_log_locked("system", f"✅ {action.upper()} completed successfully (exit=0).")
                else:
                    self._state = "failed"
                    self._progress_stage = f"{action.capitalize()} failed (exit={rc})"
                    self._append_log_locked("system", f"❌ {action.upper()} failed with exit code {rc}.")
        except Exception as exc:
            with self._lock:
                self._proc = None
                if self._job_id == job_id and self._state != "cancelled":
                    self._state = "failed"
                    self._return_code = -1
                    self._ended_at = time.time()
                    self._progress_stage = "Error launching local build"
                    self._append_log_locked("system", f"❌ Error: {exc}")
        finally:
            if saved_root_sdk is not None and not root_sdk_path.is_file():
                try:
                    root_sdk_path.write_bytes(saved_root_sdk)
                except OSError:
                    pass
