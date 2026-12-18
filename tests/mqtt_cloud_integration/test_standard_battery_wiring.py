"""Effective Standard runtime battery wiring in main/standard_product_runtime.cc.

The real translation unit is preprocessed once per compile condition, with every include except
sdkconfig.h turned into a visible marker, so each check sees exactly the code that main compiles.
Without RODAK_STANDARD_BATTERY_PROVIDER (every recipe without a validated declarative claim, ADC
on or off) the unit must hold no BatteryMonitor object, header, guard or provider branch, and must
hand UnifiedMqttService a null provider with battery reporting off. With it, the step must build
one static BatteryMonitor before the service, inject it as the fourth argument and enable battery
reporting from that same pointer. Mutations of the unit show that each check can fail.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = "main/standard_product_runtime.cc"
CXX = os.environ.get("CXX") or next(
    (found for name in ("c++", "g++", "clang++") if (found := shutil.which(name))), None)
INCLUDE_LINE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*[<"]([^>"]+)[>"].*$', re.MULTILINE)
PUNCTUATION = re.compile(r" ?([(){}\[\];,.<>*&:=!?|+-]) ?")
# sdkconfig.h as kconfgen writes it: an enabled bool is 1, a disabled one is left out.
SDKCONFIGS = {
    "adc off": "",
    "adc and leaf on": "#define CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT 1\n#define CONFIG_RODAKOS_BATTERY_ADC 1\n",
}
SERVICE = ("RODAK_EXT_BSS static rodakos::UnifiedMqttService unified_mqtt(*state.cloud_config, "
           "*state.ota_update, nullptr, battery_provider, state.light);")
ENABLE = "unified_mqtt.SetBatteryEnabled(battery_provider != nullptr);"
MONITOR = "static rodakos::BatteryMonitor battery_monitor;"
CLAIM = "if (ctx.spec != nullptr && ctx.spec->capabilities.battery) {"


def norm(code: str) -> str:
    return PUNCTUATION.sub(r"\1", " ".join(code.split()))


def preprocess(text: str, workdir: Path, sdkconfig: str, defines: tuple[str, ...]) -> str:
    unit = Path(tempfile.mkdtemp(dir=workdir))
    (unit / "inc").mkdir()
    source = unit / "standard_product_runtime.cc"
    source.write_text(INCLUDE_LINE.sub(
        lambda m: m.group(0) if m.group(1) == "sdkconfig.h" else f'rodak_include "{m.group(1)}"',
        text), encoding="utf-8")
    (unit / "inc" / "sdkconfig.h").write_text(sdkconfig, encoding="utf-8")
    command = [CXX, "-E", "-P", "-x", "c++", "-std=gnu++20", "-nostdinc", "-I", str(unit / "inc"),
               *(f"-D{define}" for define in defines), str(source)]
    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", timeout=60)
    if result.returncode != 0:
        raise AssertionError(f"preprocessing {RUNTIME} failed: {result.stderr}")
    return norm(result.stdout)


def step_body(code: str) -> str:
    key = norm("bool StepInitUnifiedMqtt(StandardCtx& ctx) {")
    if code.count(key) != 1:
        return ""
    start = code.index(key) + len(key)
    depth = 1
    for at in range(start, len(code)):
        depth += {"{": 1, "}": -1}.get(code[at], 0)
        if depth == 0:
            return code[start:at]
    return ""


def wiring_problems(code: str, provider: bool) -> list[str]:
    problems = []
    body = step_body(code)
    if not body:
        return ["StepInitUnifiedMqtt not found exactly once"]
    service = norm(SERVICE)
    if body.count(service) != 1:
        problems.append("UnifiedMqttService must be constructed once with battery_provider as its fourth argument")
    if body.count(norm(ENABLE)) != 1:
        problems.append("battery reporting must follow the injected provider")
    if re.search(r"capabilities\.battery\s?\?|SetBatteryEnabled\(ctx", body):
        problems.append("battery reporting must not follow the spec alone")
    header = 'rodak_include "phone_os/battery_monitor.h"'
    if provider:
        if code.count(header) != 1:
            problems.append("provider build must include battery_monitor.h")
        claim, monitor, assign = norm(CLAIM), norm(MONITOR), norm("battery_provider = &battery_monitor;")
        declared = norm("rodakos::BatteryStateProvider* battery_provider = nullptr;")
        for snippet, what in ((declared, "null provider default"), (claim, "spec claim check"),
                              (monitor, "static BatteryMonitor"), (assign, "provider assignment")):
            if body.count(snippet) != 1:
                problems.append(f"provider build lacks its {what}")
        if monitor in body and service in body and body.index(monitor) > body.index(service):
            problems.append("BatteryMonitor must be constructed before the service that borrows it")
        if claim in body and monitor in body and body.index(claim) > body.index(monitor):
            problems.append("BatteryMonitor must exist only behind the battery claim")
    else:
        if header in code or re.search(r"\bBatteryMonitor\b|\bbattery_monitor\b", code):
            problems.append("a build without the provider must not name BatteryMonitor")
        if "capabilities.battery" in body:
            problems.append("a build without the provider must not branch on the battery claim")
        if body.count(norm("rodakos::BatteryStateProvider* const battery_provider = nullptr;")) != 1:
            problems.append("a build without the provider must pass a constant null provider")
    return problems


class StandardBatteryWiringTests(unittest.TestCase):
    temporary: tempfile.TemporaryDirectory

    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="rodak-standard-battery-")
        cls.text = (ROOT / RUNTIME).read_text(encoding="utf-8")

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def setUp(self):
        if CXX is None:
            self.skipTest("no host C++ preprocessor")

    def code(self, defines=(), sdkconfig="", text=None):
        return preprocess(self.text if text is None else text, Path(self.temporary.name), sdkconfig,
                          tuple(defines))

    def test_without_a_validated_claim_no_monitor_is_compiled(self):
        # The root gate leaves the condition undefined; a stray 0 must behave the same.
        for name, sdkconfig in SDKCONFIGS.items():
            for defines in ((), ("RODAK_STANDARD_BATTERY_PROVIDER=0",)):
                with self.subTest(sdkconfig=name, defines=defines):
                    self.assertEqual(wiring_problems(self.code(defines, sdkconfig), provider=False), [])

    def test_validated_claim_injects_the_long_lived_monitor(self):
        for name, sdkconfig in SDKCONFIGS.items():
            with self.subTest(sdkconfig=name):
                code = self.code(("RODAK_STANDARD_BATTERY_PROVIDER=1",), sdkconfig)
                self.assertEqual(wiring_problems(code, provider=True), [])

    def test_only_the_provider_condition_changes_the_unit(self):
        """The leaf and ADC symbols alone must not change a single preprocessed token."""
        off = self.code((), SDKCONFIGS["adc off"])
        self.assertEqual(off, self.code((), SDKCONFIGS["adc and leaf on"]))
        self.assertNotEqual(off, self.code(("RODAK_STANDARD_BATTERY_PROVIDER=1",), SDKCONFIGS["adc off"]))

    def test_mutations_are_caught(self):
        mutations = {
            "injected argument replaced by nullptr": (
                "nullptr, battery_provider, state.light);", "nullptr, nullptr, state.light);", True),
            "reporting follows the spec": (
                "unified_mqtt.SetBatteryEnabled(battery_provider != nullptr);",
                "unified_mqtt.SetBatteryEnabled(ctx.spec != nullptr ? ctx.spec->capabilities.battery : false);",
                False),
            "guard ignores the provider value": (
                "#if defined(RODAK_STANDARD_BATTERY_PROVIDER) && RODAK_STANDARD_BATTERY_PROVIDER\n",
                "#if 1\n", False),
            "guard follows the generic ADC leaf": (
                "#if defined(RODAK_STANDARD_BATTERY_PROVIDER) && RODAK_STANDARD_BATTERY_PROVIDER\n",
                "#if defined(CONFIG_RODAKOS_BATTERY_ADC) && CONFIG_RODAKOS_BATTERY_ADC\n", False),
            "monitor built without the claim": (
                "    if (ctx.spec != nullptr && ctx.spec->capabilities.battery) {\n", "    if (true) {\n", True),
        }
        text = self.text.replace("\r\n", "\n")
        for name, (before, after, provider) in mutations.items():
            with self.subTest(mutation=name):
                self.assertEqual(text.count(before), 1, before)
                mutated = text.replace(before, after, 1)
                defines = ("RODAK_STANDARD_BATTERY_PROVIDER=1",) if provider else ()
                self.assertNotEqual(wiring_problems(self.code(defines, SDKCONFIGS["adc and leaf on"], mutated),
                                                    provider=provider), [], name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    args, test_args = parser.parse_known_args()
    unittest.main(argv=[__file__, *test_args])
