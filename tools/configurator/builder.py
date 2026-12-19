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
STEP_BANNER_RE = re.compile(r"^\[(\d)/5\]\s+(.*)$")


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
    board_name = str(evaluation["board"]["board"])

    artifact: dict[str, Any] = {
        "build_dir": build_rel,
        "bin_exists": bin_path.is_file(),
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

    if partition_file == "partitions_16m.csv" or board_name == "rymcu_bigsmart":
        artifact["flash_guidance"] = {
            "layout": "16 MiB Immutable Recovery + SD Staging (partitions_16m.csv)",
            "warning": (
                "Do NOT run root 'idf.py flash' or 'idf.py app-flash' on BigSmart — "
                "those target the small 2.5 MiB factory Recovery partition."
            ),
            "commands": [
                (
                    "# Package signed OTA bundle & Recovery handoff image:\n"
                    ".\\build_ota_bundle.ps1 -SigningKeyPath C:\\secure\\ota-dev-private.pem "
                    "-VerificationKeyPath C:\\secure\\ota-dev-public.pem "
                    "-SigningTaskNo ota-dev-001 -SigningVersion 0.1.7 -DevelopmentPackage"
                ),
                (
                    "# Guarded refresh preserving NVS & OTA journal:\n"
                    ".\\flash_and_test.ps1 -Port COM3 -VerifyOnly -AllowDevelopmentPackage\n"
                    ".\\flash_and_test.ps1 -Port COM3 -NoMonitor -AllowDevelopmentPackage"
                ),
            ],
        }
    else:
        artifact["flash_guidance"] = {
            "layout": "4 MiB Direct A/B OTA (partitions_4m_ab.csv)",
            "warning": "Flash immediately after building this target while gen_bmgr_codes matches.",
            "commands": [
                f"idf.py -B {build_rel} -p COM3 flash monitor",
                f"# Direct A/B OTA binary payload: {build_rel}/rodakos.bin",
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

    def start_job(self, action: str, draft: dict[str, Any]) -> dict[str, Any]:
        if action not in ("validate", "configure", "build"):
            raise ValueError(f"Unsupported action {action!r}; expected validate, configure, or build")

        evaluation = model.evaluate_recipe(draft, repo_root=self.repo_root)
        if not evaluation["valid"]:
            messages = "; ".join(f"[{e['stage']}] {e['message']}" for e in evaluation["errors"])
            raise ValueError(f"Cannot start {action}: {messages}")

        idf_env = detect_idf_environment(self.repo_root)
        if not idf_env["powershell_path"]:
            raise RuntimeError("PowerShell was not found on PATH; cannot run project build scripts.")
        if action in ("configure", "build") and not idf_env["baseline_path"]:
            raise RuntimeError(
                f"ESP-IDF v{BASELINE_IDF_VERSION} was not detected on this host. "
                "Install v6.0.2 so activate_idf.ps1 can activate the required toolchain."
            )

        with self._lock:
            if self._state == "running":
                raise RuntimeError(
                    f"Another build job (#{self._job_id}: {self._target_label}) is already running. "
                    "RodakOS shares components/gen_bmgr_codes/ and builds one target at a time."
                )
            self._job_id += 1
            job_id = self._job_id
            self._state = "running"
            self._action = action
            mode = evaluation["mode"]
            self._target_label = (
                evaluation["board"]["board"]
                if mode == "board"
                else f"{evaluation['product']} [{evaluation['board']['board']}]"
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
            args=(job_id, action, draft, evaluation, str(idf_env["powershell_path"])),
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

    def _build_powershell_script(
        self,
        action: str,
        draft: dict[str, Any],
        evaluation: dict[str, Any],
    ) -> tuple[str, Path]:
        """Prepare disk inputs (if needed) and build the PowerShell script + resolved build_dir."""
        mode = evaluation["mode"]
        board_name = evaluation["board"]["board"]
        repo_str = str(self.repo_root.resolve())

        preamble = [
            "[Console]::OutputEncoding = [System.Text.Encoding]::UTF8",
            "$OutputEncoding = [System.Text.Encoding]::UTF8",
            "$env:PYTHONUTF8 = '1'",
            "$env:PYTHONIOENCODING = 'utf-8'",
            "$ErrorActionPreference = 'Stop'",
            f"Set-Location -LiteralPath {_ps_quote(repo_str)}",
        ]

        if mode == "product":
            saved = product_io.save_declarative_product(draft, repo_root=self.repo_root)
            product_id = saved["product"]
            build_dir = self.repo_root / "build" / product_id
            self._append_log(
                "system",
                f"Saved declarative product '{product_id}' -> {saved['manifest_path']} & {saved['defaults_path']}",
            )
            if action == "validate":
                body = [
                    f".\\generate_board_config.ps1 -Product {_ps_quote(product_id)} -ValidateOnly",
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            elif action == "configure":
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
            return "\n".join(preamble + body), build_dir

        if mode == "ephemeral":
            staged = product_io.stage_ephemeral_recipe(draft, repo_root=self.repo_root)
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
            if action == "validate":
                body = [
                    (
                        f".\\generate_board_config.ps1 -Product {_ps_quote(recipe_dir)} "
                        f"-BuildDir {_ps_quote(build_dir_str)} -Isolated -ValidateOnly"
                    ),
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            elif action == "configure":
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
            return "\n".join(preamble + body), build_dir

        # Mode == "board"
        build_dir = (self.repo_root / "build" / board_name).resolve()
        build_dir_str = str(build_dir)
        base_sb = model.compute_base_stage_b_defaults(
            evaluation["board"], evaluation["features"], repo_root=self.repo_root
        )
        has_custom_stage_b = any(
            evaluation["stage_b"].get(k) != base_sb.get(k) for k in base_sb
        )

        if action == "validate":
            body = [
                f".\\generate_board_config.ps1 -Board {_ps_quote(board_name)} -Isolated -ValidateOnly",
                "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
            ]
            return "\n".join(preamble + body), build_dir

        if not has_custom_stage_b:
            if action == "configure":
                body = [
                    ". .\\activate_idf.ps1 -Version v6.0.2",
                    ".\\assert_idf6_environment.ps1",
                    f".\\generate_board_config.ps1 -Board {_ps_quote(board_name)} -Isolated",
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            else:
                body = [
                    ". .\\activate_idf.ps1 -Version v6.0.2",
                    f".\\build_rodakos.ps1 -Board {_ps_quote(board_name)} -Isolated",
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            return "\n".join(preamble + body), build_dir

        # Board mode with custom Stage B Kconfig overrides in isolated build/<board>/
        sdk_posix = (build_dir / "sdkconfig").as_posix()
        lock_posix = (build_dir / "dependencies.lock").as_posix()
        studio_def_path = build_dir / "sdkconfig.defaults.studio"
        studio_def_posix = studio_def_path.as_posix()
        studio_def_text = evaluation["preview"]["sdkconfig_defaults_user"]
        board_defaults_list = [
            (self.repo_root / rel).resolve().as_posix()
            for rel in evaluation["board"]["sdkconfig_defaults"]
        ]
        bmgr_def = (self.repo_root / "components/gen_bmgr_codes/board_manager.defaults").resolve().as_posix()
        combined_defaults = ";".join([bmgr_def, *board_defaults_list, studio_def_posix])
        final_idf_step = "reconfigure" if action == "configure" else "build"

        body = [
            ". .\\activate_idf.ps1 -Version v6.0.2",
            ".\\assert_idf6_environment.ps1",
            f"if (Test-Path -LiteralPath {_ps_quote(build_dir_str)}) {{ Remove-Item -Recurse -Force -LiteralPath {_ps_quote(build_dir_str)} }}",
            f".\\generate_board_config.ps1 -Board {_ps_quote(board_name)} -BuildDir {_ps_quote(build_dir_str)} -Isolated",
            "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
            (
                f"[System.IO.File]::WriteAllText({_ps_quote(str(studio_def_path))}, "
                f"{_ps_quote(studio_def_text)}, (New-Object System.Text.UTF8Encoding($false)))"
            ),
            (
                f"$selPath = Join-Path {_ps_quote(build_dir_str)} 'rodakos_selected_board.cmake'; "
                f"$selRaw = Get-Content -LiteralPath $selPath -Raw -Encoding UTF8; "
                f"$selRaw = $selRaw -replace '\\)\\s*$', ('    \"' + {_ps_quote(studio_def_posix)} + '\"`n)`n'); "
                f"[System.IO.File]::WriteAllText($selPath, $selRaw, (New-Object System.Text.UTF8Encoding($false)))"
            ),
            f"if (Test-Path -LiteralPath {_ps_quote(str(build_dir / 'sdkconfig'))}) {{ Remove-Item -Force -LiteralPath {_ps_quote(str(build_dir / 'sdkconfig'))} }}",
            f"$env:SDKCONFIG_DEFAULTS = {_ps_quote(combined_defaults)}",
            (
                f"idf.py -B {_ps_quote(build_dir_str)} "
                f"-D {_ps_quote('SDKCONFIG=' + sdk_posix)} "
                f"-D {_ps_quote('RODAKOS_DEPENDENCIES_LOCK=' + lock_posix)} "
                f"-D {_ps_quote('SDKCONFIG_DEFAULTS=' + combined_defaults)} "
                f"reconfigure"
            ),
            "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
        ]
        if final_idf_step == "build":
            body.extend(
                [
                    (
                        f"idf.py -B {_ps_quote(build_dir_str)} "
                        f"-D {_ps_quote('SDKCONFIG=' + sdk_posix)} "
                        f"-D {_ps_quote('RODAKOS_DEPENDENCIES_LOCK=' + lock_posix)} "
                        f"build"
                    ),
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                ]
            )
        return "\n".join(preamble + body), build_dir

    def _run_job_thread(
        self,
        job_id: int,
        action: str,
        draft: dict[str, Any],
        evaluation: dict[str, Any],
        ps_exe: str,
    ) -> None:
        try:
            self._append_log(
                "system",
                f"▶ Starting RodakOS local {action.upper()} for {self._target_label}...",
            )
            ps_script, build_dir = self._build_powershell_script(action, draft, evaluation)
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
            if rc == 0 and action in ("configure", "build"):
                artifact_report = inspect_build_artifacts(
                    build_dir, evaluation, repo_root=self.repo_root
                )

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
