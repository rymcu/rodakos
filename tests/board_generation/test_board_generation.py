"""Exercise multi-board ownership, YAML generation, partitions, CMake overlays, and path normalization."""

import contextlib
import importlib
import io
import json
import logging
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

import yaml


REPO_ROOT = Path(__file__).resolve().parents[2]
BMGR_ROOT = REPO_ROOT / 'components' / 'esp_board_manager'
BOARD_COMPONENT = 'rodakos_hal_boards'

HEADLESS_BOARDS = {
    'rymcu_esp32_devkitc': {
        'chip': 'esp32',
        'boot_gpio': 0,
        'rgb_gpio': 17,
        'i2c_sda': 21,
        'i2c_scl': 22,
        'forbidden_gpios': set(range(6, 12)),
    },
    'rymcu_esp32c3_devkitm_1': {
        'chip': 'esp32c3',
        'boot_gpio': 9,
        'rgb_gpio': 8,
        'i2c_sda': 4,
        'i2c_scl': 5,
        'forbidden_gpios': set(),
    },
    'rymcu_esp32s3_devkitc_1': {
        'chip': 'esp32s3',
        'boot_gpio': 0,
        'rgb_gpio': 38,
        'i2c_sda': 8,
        'i2c_scl': 9,
        'forbidden_gpios': set(),
    },
}

ALL_BOARDS = ('rymcu_bigsmart', *HEADLESS_BOARDS.keys())
# Components project() resolves for every RodakOS board, which the root post-project gate requires.
ROOT_CORE_COMPONENTS = (
    'rodakos_core', 'rodakos_cloud', 'rodak_ota_state', 'rodakos_hal_boards', 'esp_board_manager',
    'gen_bmgr_codes', 'main',
)


def kconfgen_cmake(values):
    """sdkconfig.cmake in kconfgen's write_cmake form: bool n is "", an invisible symbol is absent."""
    lines = [f'set({name} "{value}")' for name, value in values.items()]
    lines.append('set(CONFIGS_LIST ' + ';'.join(values) + ')')
    return '\n'.join(lines) + '\n'


def load_board_manager():
    if str(BMGR_ROOT) not in sys.path:
        sys.path.insert(0, str(BMGR_ROOT))
    generator = importlib.import_module('gen_bmgr_config_codes')
    logger = importlib.import_module('generators.utils.logger')
    return generator.BoardConfigGenerator, logger.get_global_log_level, logger.set_global_log_level


BoardConfigGenerator, get_global_log_level, set_global_log_level = load_board_manager()


class BoardGenerationTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='rodak board generation ')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.component = self.root / 'components' / BOARD_COMPONENT
        shutil.copytree(REPO_ROOT / 'components' / BOARD_COMPONENT, self.component)
        self.board = self.component / 'boards' / 'rymcu' / 'rymcu_bigsmart'
        self.generated = self.root / 'components' / 'gen_bmgr_codes'
        resources = self.root / 'board manager resources'
        resources.mkdir()
        for resource_subdir in ('peripherals', 'devices', 'include'):
            shutil.copytree(BMGR_ROOT / resource_subdir, resources / resource_subdir)
        # 构造器会创建 gen_codes；使用临时资源根，避免触碰仓库内的生成目录。
        self.addCleanup(set_global_log_level, get_global_log_level())
        set_global_log_level(logging.WARNING)
        with contextlib.redirect_stdout(io.StringIO()):
            self.generator = BoardConfigGenerator(resources, project_dir=str(self.root))

    def board_dir(self, board_name: str) -> Path:
        return self.component / 'boards' / 'rymcu' / board_name

    def generate(self, board=None, selected_board='rymcu_bigsmart', full_parse=False):
        board = board or self.board_dir(selected_board)
        if full_parse:
            self.generator.clear_gen_bmgr_codes_directory(str(self.root))
            peripherals_dict, periph_name_map, peripheral_types = self.generator.process_peripherals(
                str(board / 'board_peripherals.yaml')
            )
            device_types, device_subtypes = self.generator.process_devices(
                str(board / 'board_devices.yaml'),
                peripherals_dict,
                periph_name_map,
                str(board),
            )
            self.generator.write_board_info(
                str(board),
                out_path=str(self.generated / 'gen_board_info.c'),
            )
            chip_name = self.generator.get_chip_name_from_board_path(str(board))
            self.assertIsNotNone(chip_name)
            self.generator.sdkconfig_manager.generate_board_manager_defaults(
                board_path=str(board),
                project_path=str(self.root),
                board_name=selected_board,
                chip_name=chip_name,
                output_file=str(self.generated / 'board_manager.defaults'),
                device_types=device_types,
                peripheral_types=peripheral_types,
                device_subtypes=device_subtypes,
            )
        dependencies = {}
        device_file = board / 'board_devices.yaml'
        if device_file.is_file():
            devices = yaml.safe_load(device_file.read_text(encoding='utf-8'))['devices']
            for device in devices:
                dependencies.update(device.get('dependencies', {}))
        self.assertTrue(
            self.generator.setup_gen_bmgr_codes_component(
                str(self.root), str(board), dependencies, selected_board
            )
        )

    def evaluate_sources(self, include_board=True, rodakos_board=None, expect_success=True):
        cmake = shutil.which('cmake')
        if cmake is None:
            self.skipTest('需要 cmake 以脚本模式读取真实组件注册；不执行构建')
        harness = self.root / 'inspect registration.cmake'
        report = self.root / 'registration.txt'
        harness.write_text(
            r'''
cmake_minimum_required(VERSION 3.16)
file(WRITE "${REPORT}" "")
set(CMAKE_SOURCE_DIR "${PROJECT_ROOT}")
set(CMAKE_BINARY_DIR "${PROJECT_ROOT}/build")
function(idf_component_register)
    cmake_parse_arguments(ARG "" "" "SRCS;SRC_DIRS;INCLUDE_DIRS;REQUIRES" ${ARGN})
    if(ARG_SRCS)
        foreach(source IN LISTS ARG_SRCS)
            get_filename_component(source "${source}" ABSOLUTE BASE_DIR "${COMPONENT_DIR}")
            file(APPEND "${REPORT}" "source|${COMPONENT_NAME}|${source}\n")
        endforeach()
    else()
        foreach(directory IN LISTS ARG_SRC_DIRS)
            get_filename_component(directory "${directory}" ABSOLUTE BASE_DIR "${COMPONENT_DIR}")
            file(GLOB sources "${directory}/*.c" "${directory}/*.cpp" "${directory}/*.cc" "${directory}/*.S")
            foreach(source IN LISTS sources)
                file(APPEND "${REPORT}" "source|${COMPONENT_NAME}|${source}\n")
            endforeach()
        endforeach()
    endif()
    foreach(inc IN LISTS ARG_INCLUDE_DIRS)
        get_filename_component(inc "${inc}" ABSOLUTE BASE_DIR "${COMPONENT_DIR}")
        file(APPEND "${REPORT}" "include|${COMPONENT_NAME}|${inc}\n")
    endforeach()
    foreach(dependency IN LISTS ARG_REQUIRES)
        file(APPEND "${REPORT}" "requires|${COMPONENT_NAME}|${dependency}\n")
    endforeach()
endfunction()
function(idf_component_set_property)
endfunction()
if(INCLUDE_BOARD)
    set(COMPONENT_NAME rodakos_hal_boards)
    set(COMPONENT_DIR "${PROJECT_ROOT}/components/${COMPONENT_NAME}")
    include("${COMPONENT_DIR}/CMakeLists.txt")
endif()
if(EXISTS "${PROJECT_ROOT}/components/gen_bmgr_codes/CMakeLists.txt")
    set(COMPONENT_NAME gen_bmgr_codes)
    set(COMPONENT_DIR "${PROJECT_ROOT}/components/${COMPONENT_NAME}")
    include("${COMPONENT_DIR}/CMakeLists.txt")
endif()
''',
            encoding='utf-8',
        )
        cmd = [
            cmake,
            f'-DPROJECT_ROOT={self.root.as_posix()}',
            f'-DREPORT={report.as_posix()}',
            f'-DINCLUDE_BOARD={"ON" if include_board else "OFF"}',
        ]
        if rodakos_board is not None:
            cmd.append(f'-DRODAKOS_BOARD={rodakos_board}')
        cmd.extend(['-P', str(harness)])
        result = subprocess.run(
            cmd,
            cwd=self.root,
            capture_output=True,
            text=True,
            encoding='utf-8',
            timeout=30,
        )
        if not expect_success:
            self.assertNotEqual(result.returncode, 0)
            return result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return [line.split('|', 2) for line in report.read_text(encoding='utf-8').splitlines()]

    def find_powershell(self):
        return shutil.which('pwsh') or shutil.which('powershell')

    def normalize_paths(self):
        shell = self.find_powershell()
        if shell is None:
            self.skipTest('路径集成测试需要 PowerShell (pwsh 或 powershell)')
        script = self.root / 'fix_gen_paths.ps1'
        shutil.copyfile(REPO_ROOT / 'fix_gen_paths.ps1', script)
        args = [shell, '-NoLogo', '-NoProfile', '-NonInteractive']
        if Path(shell).stem.lower() == 'powershell':
            args.extend(['-ExecutionPolicy', 'Bypass'])
        args.extend(['-File', str(script)])
        result = subprocess.run(
            args,
            cwd=self.root,
            capture_output=True,
            text=True,
            encoding='utf-8',
            errors='replace',
            timeout=30,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def portable_snapshot(self):
        return {
            name: (self.generated / name).read_bytes()
            for name in ('CMakeLists.txt', 'idf_component.yml')
        }

    def test_bigsmart_setup_has_one_source_owner_and_generated_tables_remain(self):
        self.generate()
        table = self.generated / 'gen_board_device_config.c'
        table.write_text('const int fixture_generated_table = 1;\n', encoding='utf-8')
        registrations = self.evaluate_sources()
        setup = (self.board / 'setup_device.c').resolve()
        self.assertEqual(
            [
                owner
                for kind, owner, value in registrations
                if kind == 'source' and Path(value).resolve() == setup
            ],
            [BOARD_COMPONENT],
        )
        self.assertEqual(
            [
                owner
                for kind, owner, value in registrations
                if kind == 'source' and Path(value).resolve() == table.resolve()
            ],
            ['gen_bmgr_codes'],
        )
        bigsmart_requires = [
            value
            for kind, owner, value in registrations
            if kind == 'requires' and owner == BOARD_COMPONENT
        ]
        self.assertEqual(
            bigsmart_requires,
            [
                'esp_board_manager',
                'esp_io_expander_pca9557',
                'esp_lcd',
                'esp_lcd_touch_gt911',
            ],
        )
        self.assertIn(['requires', 'gen_bmgr_codes', BOARD_COMPONENT], registrations)
        self.assertIn(['requires', 'gen_bmgr_codes', 'esp_board_manager'], registrations)
        for kind, _, value in registrations:
            if kind == 'source':
                self.assertTrue(Path(value).is_file(), value)
            self.assertNotIn('brookesia_hal_boards', value)

    def test_repeated_generation_is_identical(self):
        self.generate()
        first = self.portable_snapshot()
        self.generate()
        self.assertEqual(first, self.portable_snapshot())

    def test_external_board_source_is_still_registered(self):
        board = self.root / 'external boards' / 'fixture_board'
        board.mkdir(parents=True)
        source = board / 'setup_fixture.c'
        source.write_text('void fixture_board_setup(void) {}\n', encoding='utf-8')
        self.generate(board, 'fixture_board')
        registrations = self.evaluate_sources(include_board=False)
        self.assertEqual(
            [
                owner
                for kind, owner, value in registrations
                if kind == 'source' and Path(value).resolve() == source.resolve()
            ],
            ['gen_bmgr_codes'],
        )

    def test_generated_paths_resolve_after_normalization_and_remain_idempotent(self):
        self.generate()
        self.normalize_paths()
        first = self.portable_snapshot()
        for contents in first.values():
            text = contents.decode('utf-8-sig')
            self.assertNotIn(str(self.root), text)
            self.assertNotIn(self.root.as_posix(), text)
            self.assertNotIn('brookesia_hal_boards', text)
        manifest = yaml.safe_load(first['idf_component.yml'].decode('utf-8-sig'))
        dependency = manifest['dependencies']['esp_io_expander_pca9557']['override_path']
        self.assertFalse(Path(dependency).is_absolute())
        resolved = (self.generated / dependency.replace('\\', '/')).resolve()
        self.assertEqual(resolved, (self.board / 'components' / 'esp_io_expander_pca9557').resolve())
        self.assertTrue((resolved / 'idf_component.yml').is_file())
        self.evaluate_sources()
        self.normalize_paths()
        self.assertEqual(first, self.portable_snapshot())
        self.generate()
        self.normalize_paths()
        self.assertEqual(first, self.portable_snapshot())

    def generated_dependencies(self):
        manifest = yaml.safe_load((self.generated / 'idf_component.yml').read_text(encoding='utf-8-sig'))
        return manifest.get('dependencies') or {}

    def test_board_device_edges_follow_each_boards_own_generation(self):
        # The HAL manifest pins no board device itself: BigSmart's generated gen_bmgr_codes manifest
        # carries the local PCA9557 override and the GT911 edge on every pass, cold or warm, while
        # the touch-free boards generate neither edge nor the touch symbol the HAL pin matches on.
        self.generate(selected_board='rymcu_bigsmart', full_parse=True)
        dependencies = self.generated_dependencies()
        override = dependencies['esp_io_expander_pca9557']['override_path']
        self.assertEqual((self.generated / override.replace('\\', '/')).resolve(),
                         (self.board / 'components' / 'esp_io_expander_pca9557').resolve())
        self.assertEqual(dependencies['espressif/esp_lcd_touch_gt911'], '*')
        for dependency in dependencies.values():
            self.assertFalse(isinstance(dependency, dict) and ('rules' in dependency or 'matches' in dependency))
        defaults = (self.generated / 'board_manager.defaults').read_text(encoding='utf-8')
        self.assertIn('CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT=y', defaults)
        self.assertIn('CONFIG_ESP_BOARD_DEV_GPIO_EXPANDER_SUPPORT=y', defaults)
        for board_name in HEADLESS_BOARDS:
            with self.subTest(board=board_name):
                self.generate(board=self.board_dir(board_name), selected_board=board_name, full_parse=True)
                generated = self.generated_dependencies()
                self.assertFalse({'esp_io_expander_pca9557', 'espressif/esp_lcd_touch_gt911',
                                  'esp_lcd_touch_gt911'} & set(generated), generated)
                defaults = (self.generated / 'board_manager.defaults').read_text(encoding='utf-8')
                self.assertNotIn('CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT=y', defaults)
                self.assertNotIn('CONFIG_ESP_BOARD_DEV_GPIO_EXPANDER_SUPPORT=y', defaults)

    def test_hal_manifest_pins_gt911_only_under_generated_touch_support(self):
        hal = yaml.safe_load((REPO_ROOT / 'components' / BOARD_COMPONENT / 'idf_component.yml').read_text(
            encoding='utf-8'))
        self.assertEqual(set(hal['dependencies']), {'espressif/esp_lcd_touch_gt911'})
        gt911 = hal['dependencies']['espressif/esp_lcd_touch_gt911']
        self.assertEqual(gt911['version'], '1.2.0~3')
        self.assertNotIn('rules', gt911)
        self.assertEqual(gt911['matches'], [{'if': '$CONFIG{ESP_BOARD_DEV_LCD_TOUCH_SUPPORT} == True'}])
        # The same key already selects esp_board_manager's esp_lcd_touch edge, so this adds no
        # Kconfig lookup the first component-manager pass did not already make.
        bmgr = yaml.safe_load((BMGR_ROOT / 'idf_component.yml').read_text(encoding='utf-8'))
        self.assertIn(gt911['matches'][0], bmgr['dependencies']['espressif/esp_lcd_touch']['matches'])
        ui = yaml.safe_load((REPO_ROOT / 'rodakos_modules' / 'rodakos_ui' / 'idf_component.yml').read_text(
            encoding='utf-8'))
        self.assertEqual(set(ui['dependencies']), {'lvgl/lvgl', 'esp_lvgl_port', 'idf'})
        self.assertEqual(ui['dependencies']['lvgl/lvgl']['version'], '9.3.0')
        self.assertEqual(ui['dependencies']['esp_lvgl_port']['version'], '2.8.0~1')
        lock = yaml.safe_load((REPO_ROOT / 'dependencies.lock').read_text(encoding='utf-8'))
        self.assertEqual(lock['dependencies']['espressif/esp_lcd_touch_gt911']['version'], gt911['version'])
        for direct in ('esp_io_expander_pca9557', 'espressif/esp_lcd_touch_gt911'):
            self.assertIn(direct, lock['direct_dependencies'])

    def test_all_headless_boards_parse_and_generate_expected_hardware_tables(self):
        for board_name, expected in HEADLESS_BOARDS.items():
            with self.subTest(board=board_name):
                bdir = self.board_dir(board_name)
                self.assertTrue((bdir / 'board_info.yaml').is_file())
                self.assertTrue((bdir / 'board_peripherals.yaml').is_file())
                self.assertTrue((bdir / 'board_devices.yaml').is_file())
                self.assertTrue((bdir / 'sdkconfig.defaults.board').is_file())

                self.generate(board=bdir, selected_board=board_name, full_parse=True)

                info_c = (self.generated / 'gen_board_info.c').read_text(encoding='utf-8')
                periph_c = (self.generated / 'gen_board_periph_config.c').read_text(encoding='utf-8')
                device_c = (self.generated / 'gen_board_device_config.c').read_text(encoding='utf-8')
                defaults_txt = (self.generated / 'board_manager.defaults').read_text(encoding='utf-8')

                self.assertIn(f'.name = "{board_name}"', info_c)
                self.assertIn(f'.chip = "{expected["chip"]}"', info_c)
                self.assertIn(f'CONFIG_IDF_TARGET="{expected["chip"]}"', defaults_txt)
                self.assertIn(f'CONFIG_ESP_BOARD_{board_name.upper()}=y', defaults_txt)
                self.assertIn('CONFIG_ESP_BOARD_PERIPH_I2C_SUPPORT=y', defaults_txt)
                self.assertIn('CONFIG_ESP_BOARD_PERIPH_GPIO_SUPPORT=y', defaults_txt)
                self.assertIn('CONFIG_ESP_BOARD_DEV_BUTTON_SUPPORT=y', defaults_txt)
                self.assertIn('CONFIG_ESP_BOARD_DEV_BUTTON_SUB_GPIO_SUPPORT=y', defaults_txt)
                self.assertIn('CONFIG_ESP_BOARD_DEV_LED_STRIP_SUPPORT=y', defaults_txt)
                self.assertIn('CONFIG_ESP_BOARD_DEV_LED_STRIP_SUB_RMT_SUPPORT=y', defaults_txt)

                self.assertIn('.i2c_port = I2C_NUM_0', periph_c)
                self.assertIn(f'.sda_io_num = {expected["i2c_sda"]},', periph_c)
                self.assertIn(f'.scl_io_num = {expected["i2c_scl"]},', periph_c)
                self.assertIn('.enable_internal_pullup = true', periph_c)
                self.assertIn(f'.pin_bit_mask = BIT64({expected["boot_gpio"]}),', periph_c)

                self.assertIn('.name = "boot_button"', device_c)
                self.assertIn('.long_press_time = 5000,', device_c)
                self.assertIn('.short_press_time = 300,', device_c)
                self.assertIn('.active_level = 0,', device_c)
                self.assertIn('.single_click = 1,', device_c)
                self.assertIn('.double_click = 1,', device_c)
                self.assertIn('.long_press_start = 1,', device_c)

                self.assertIn('.name = "rgb_light"', device_c)
                self.assertIn('.chip = "ws2812"', device_c)
                self.assertIn('.sub_type = "rmt"', device_c)
                self.assertIn(f'.strip_gpio_num = {expected["rgb_gpio"]},', device_c)
                self.assertIn('.max_leds = 1,', device_c)
                self.assertIn('.color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,', device_c)
                self.assertIn('.id = "board_rgb"', device_c)
                self.assertIn('.title = "Board RGB"', device_c)

                if expected['forbidden_gpios']:
                    used_gpios = {
                        expected['boot_gpio'],
                        expected['rgb_gpio'],
                        expected['i2c_sda'],
                        expected['i2c_scl'],
                    }
                    self.assertTrue(used_gpios.isdisjoint(expected['forbidden_gpios']))

        s3_retired_overlay = self.board_dir('rymcu_esp32s3_devkitc_1') / 'sdkconfig.psram.overlay'
        self.assertFalse(s3_retired_overlay.exists())
        s3_psram_product = REPO_ROOT / 'products' / 'esp32s3_devkitc_psram_node'
        self.assertTrue((s3_psram_product / 'product.json').is_file())
        self.assertIn(
            'CONFIG_SPIRAM=y',
            (s3_psram_product / 'sdkconfig.defaults.user').read_text(encoding='utf-8'),
        )
        s3_base = (self.board_dir('rymcu_esp32s3_devkitc_1') / 'sdkconfig.defaults.board').read_text(
            encoding='utf-8'
        )
        self.assertIn('# CONFIG_SPIRAM is not set', s3_base)

    def test_hal_boards_cmake_selection_and_selected_board_persistence(self):
        build_dir = self.root / 'build'
        build_dir.mkdir(exist_ok=True)
        selected_cmake = build_dir / 'rodakos_selected_board.cmake'

        for board_name in HEADLESS_BOARDS:
            with self.subTest(board=board_name):
                self.generate(selected_board=board_name, full_parse=True)
                selected_cmake.write_text(
                    f'set(RODAKOS_BOARD "{board_name}" CACHE STRING "Selected RodakOS board" FORCE)\n',
                    encoding='utf-8',
                )
                registrations = self.evaluate_sources(include_board=True, rodakos_board=None)
                requires = [
                    value
                    for kind, owner, value in registrations
                    if kind == 'requires' and owner == BOARD_COMPONENT
                ]
                self.assertEqual(requires, ['esp_board_manager', 'driver'])
                includes = [
                    Path(value).resolve()
                    for kind, owner, value in registrations
                    if kind == 'include' and owner == BOARD_COMPONENT
                ]
                self.assertEqual(includes, [self.board_dir(board_name).resolve()])

                if self.find_powershell() is not None:
                    self.normalize_paths()
                    normalized_cmake = (self.generated / 'CMakeLists.txt').read_text(encoding='utf-8')
                    self.assertNotIn(str(self.root), normalized_cmake)
                    self.assertNotIn(self.root.as_posix(), normalized_cmake)
                    self.assertRegex(normalized_cmake, r'(?m)^\s*SRC_DIRS\s+"\."\s*$')

        error_output = self.evaluate_sources(
            include_board=True,
            rodakos_board='unknown_board',
            expect_success=False,
        )
        self.assertIn("Unsupported RODAKOS_BOARD 'unknown_board'", error_output)

    def test_partitions_4m_ab_and_headless_defaults_invariants(self):
        partitions_4m = (REPO_ROOT / 'partitions_4m_ab.csv').read_text(encoding='utf-8')
        entries = []
        for raw_line in partitions_4m.splitlines():
            line = raw_line.strip()
            if not line or line.startswith('#'):
                continue
            parts = [part.strip() for part in line.split(',')]
            self.assertGreaterEqual(len(parts), 5, line)
            name, ptype, subtype, offset_str, size_str = parts[:5]
            self.assertRegex(offset_str, r'^0x[0-9a-fA-F]+$')
            self.assertRegex(size_str, r'^0x[0-9a-fA-F]+$')
            offset = int(offset_str, 16)
            size = int(size_str, 16)
            self.assertGreater(size, 0)
            self.assertEqual(offset % 0x1000, 0, name)
            self.assertEqual(size % 0x1000, 0, name)
            if ptype == 'app':
                self.assertEqual(offset % 0x10000, 0, name)
            entries.append((name, ptype, subtype, offset, size))

        by_name = {entry[0]: entry for entry in entries}
        self.assertEqual(
            list(by_name.keys()),
            ['nvs', 'otadata', 'phy_init', 'ota_0', 'ota_1', 'coredump'],
        )
        self.assertEqual(by_name['ota_0'][3:], (0x20000, 0x1D0000))
        self.assertEqual(by_name['ota_1'][3:], (0x1F0000, 0x1D0000))
        self.assertEqual(by_name['coredump'][3:], (0x3C0000, 0x10000))

        previous_end = 0
        for name, _, _, offset, size in entries:
            self.assertGreaterEqual(offset, previous_end, name)
            previous_end = offset + size
        self.assertLessEqual(previous_end, 0x400000)

        headless_defaults = (REPO_ROOT / 'sdkconfig.defaults.headless').read_text(encoding='utf-8')
        required_lines = (
            'CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y',
            'CONFIG_PARTITION_TABLE_CUSTOM=y',
            'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_4m_ab.csv"',
            'CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y',
            '# CONFIG_SPIRAM is not set',
            'CONFIG_BT_ENABLED=n',
            'CONFIG_ESP_WIFI_IRAM_OPT=n',
            'CONFIG_ESP_WIFI_RX_IRAM_OPT=n',
            'CONFIG_COMPILER_CXX_EXCEPTIONS=y',
            'CONFIG_COMPILER_CXX_RTTI=y',
            'CONFIG_MBEDTLS_THREADING_C=y',
            'CONFIG_MBEDTLS_THREADING_PTHREAD=y',
            'CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC=y',
            'CONFIG_MQTT_REPORT_DELETED_MESSAGES=y',
            'CONFIG_LWIP_IPV6=y',
            'CONFIG_MDNS_TASK_CREATE_FROM_INTERNAL=y',
            'CONFIG_MDNS_MEMORY_ALLOC_INTERNAL=y',
        )
        for expected_line in required_lines:
            self.assertIn(expected_line, headless_defaults)
        self.assertIsNone(re.search(r'(?m)^CONFIG_SPIRAM=y\s*$', headless_defaults))

        bigsmart_defaults = (REPO_ROOT / 'sdkconfig.defaults').read_text(encoding='utf-8')
        self.assertIn('CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y', bigsmart_defaults)
        self.assertIn('CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_16m.csv"', bigsmart_defaults)
        self.assertIn('CONFIG_SPIRAM=y', bigsmart_defaults)

    def test_root_cmakelists_conditional_overlays_and_board_pinning(self):
        cmake = shutil.which('cmake')
        if cmake is None:
            self.skipTest('需要 cmake 以脚本模式验证根 CMakeLists.txt')

        shutil.copyfile(REPO_ROOT / 'CMakeLists.txt', self.root / 'CMakeLists.txt')
        shutil.copyfile(REPO_ROOT / 'sdkconfig.defaults', self.root / 'sdkconfig.defaults')
        shutil.copyfile(REPO_ROOT / 'sdkconfig.defaults.headless', self.root / 'sdkconfig.defaults.headless')

        fake_idf = self.root / 'fake_idf'
        (fake_idf / 'tools' / 'cmake').mkdir(parents=True)
        (fake_idf / 'tools' / 'cmake' / 'project.cmake').write_text(
            r'''
set(PROJECT_DIR "${CMAKE_CURRENT_LIST_DIR}")
function(idf_build_set_property prop val)
    file(APPEND "${REPORT}" "build_prop|${prop}|${val}\n")
    set_property(GLOBAL APPEND PROPERTY RODAK_FAKE_BUILD_PROPERTIES "${prop}")
    set_property(GLOBAL PROPERTY "RODAK_FAKE_BUILD_PROP_${prop}" "${val}")
endfunction()
macro(project name)
    file(APPEND "${REPORT}" "project|${name}|${RODAKOS_BOARD}|${IDF_TARGET}|${SDKCONFIG_DEFAULTS}\n")
    # ESP-IDF __build_process_project_includes re-exports every build property as a variable.
    get_property(_fake_props GLOBAL PROPERTY RODAK_FAKE_BUILD_PROPERTIES)
    foreach(_fake_prop IN LISTS _fake_props)
        get_property(_fake_val GLOBAL PROPERTY "RODAK_FAKE_BUILD_PROP_${_fake_prop}")
        set(${_fake_prop} "${_fake_val}")
    endforeach()
endmacro()
function(idf_build_get_property out_var prop)
    if(prop STREQUAL "PYTHON")
        set(${out_var} "${FAKE_PYTHON}" PARENT_SCOPE)
    elseif(prop STREQUAL "BUILD_COMPONENTS")
        set(${out_var} "${FAKE_BUILD_COMPONENTS}" PARENT_SCOPE)
    elseif(prop STREQUAL "SDKCONFIG_CMAKE")
        set(${out_var} "${FAKE_SDKCONFIG_CMAKE}" PARENT_SCOPE)
    endif()
endfunction()
function(idf_component_get_property out_var comp prop)
    if(comp STREQUAL "gen_bmgr_codes" AND prop STREQUAL "COMPONENT_DIR")
        set(${out_var} "${PROJECT_ROOT}/components/gen_bmgr_codes" PARENT_SCOPE)
    else()
        set(${out_var} "${comp}_${prop}" PARENT_SCOPE)
    endif()
endfunction()
function(target_compile_definitions target scope def)
    file(APPEND "${REPORT}" "compile_def|${target}|${def}\n")
endfunction()
function(target_compile_options)
endfunction()
''',
            encoding='utf-8',
        )

        cmake_dir = self.root / 'cmake'
        cmake_dir.mkdir()
        overlay_files = (
            'codec_volume_patch.cmake',
            'mqtt_event_patch.cmake',
            'websocket_redirect_patch.cmake',
            'lodepng_patch.cmake',
            'cjson_patch.cmake',
            'screen_jpeg_allocator.cmake',
            'camera_teardown_patch.cmake',
            'camera_teardown_diagnostics.cmake',
            'dvp_deinit_patch.cmake',
            'dvp_rcc_patch.cmake',
            'aes_dma_cleanup_patch.cmake',
        )
        for name in overlay_files:
            extra = ''
            if name == 'lodepng_patch.cmake':
                extra = (
                    'function(rodak_apply_lodepng_patch target dir root py)\n'
                    '    file(APPEND "${REPORT}" "apply|lodepng|${target}\n")\n'
                    'endfunction()\n'
                )
            elif name == 'cjson_patch.cmake':
                extra = (
                    'function(rodak_apply_cjson_patch target dir root py)\n'
                    '    file(APPEND "${REPORT}" "apply|cjson|${target}\n")\n'
                    'endfunction()\n'
                )
            (cmake_dir / name).write_text(
                f'file(APPEND "${{REPORT}}" "overlay|{name}\\n")\n{extra}',
                encoding='utf-8',
            )

        runner = self.root / 'run_root_cmake.cmake'
        runner.write_text(
            r'''
file(WRITE "${REPORT}" "")
set(CMAKE_BINARY_DIR "${PROJECT_ROOT}/build")
include("${PROJECT_ROOT}/CMakeLists.txt")
''',
            encoding='utf-8',
        )
        report = self.root / 'root_report.txt'
        env = os.environ.copy()
        env['IDF_PATH'] = fake_idf.as_posix()

        def run_case(build_components, sdkconfig):
            sdkconfig_cmake = self.root / 'sdkconfig.cmake'
            sdkconfig_cmake.write_text(kconfgen_cmake(sdkconfig), encoding='utf-8')
            build_components = ';'.join((*ROOT_CORE_COMPONENTS, build_components))
            result = subprocess.run(
                [
                    cmake,
                    f'-DPROJECT_ROOT={self.root.as_posix()}',
                    f'-DREPORT={report.as_posix()}',
                    f'-DFAKE_BUILD_COMPONENTS={build_components}',
                    f'-DFAKE_SDKCONFIG_CMAKE={sdkconfig_cmake.as_posix()}',
                    # The gate reads the BigSmart battery metadata with the build's PYTHON.
                    f'-DFAKE_PYTHON={Path(sys.executable).as_posix()}',
                    '-P',
                    str(runner),
                ],
                cwd=self.root,
                env=env,
                capture_output=True,
                text=True,
                encoding='utf-8',
                timeout=30,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            return report.read_text(encoding='utf-8').splitlines()

        # 1. Default (no rodakos_selected_board.cmake): BigSmart preserves all overlays. Every
        # optional-module component is in BUILD_COMPONENTS, so the Stage A gate must still see the
        # full feature list after project() re-exports build properties as variables. This recipe
        # reads the BigSmart battery ADC, so Board Manager first writes its real metadata.
        self.generate(full_parse=True)
        self.generator.write_board_metadata(
            'rymcu_bigsmart',
            self.generator.get_chip_name_from_board_path(str(self.board)),
            str(self.generated / 'gen_board_metadata.yaml'),
        )
        (self.generated / '.rodakos_amend_hash').write_text('none\n', encoding='utf-8')
        bigsmart_lines = run_case(
            'espressif__mqtt;espressif__cjson;lvgl__lvgl;espressif__esp_lvgl_port;rodakos_ui;'
            'rodak_appearance;rodakos_fonts;espressif__esp-sr;rodakos_voice;espressif__esp_video;'
            'rodakos_camera;quirc;esp_peer;espressif__esp_libsrtp;rodakos_rtc;espressif__esp_tinyusb;'
            'espressif__tinyusb;rodakos_usb_msc;rodakos_storage;rodakos_jpeg_alloc;rodakos_audio;'
            'rodakos_apps',
            {
                'CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT': 'y',
                'CONFIG_RODAKOS_BATTERY_ADC': 'y',
                'CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING': 'y',
                'CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING': 'y',
                'CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY': 'y',
                'CONFIG_RODAKOS_STORAGE_WEB_FILES': 'y',
                'CONFIG_RODAKOS_UI_CJK_FONT': 'y',
                'CONFIG_RODAKOS_UI_LUNAR_FONT': 'y',
                'CONFIG_RODAKOS_UI_BOOT_LOGO_FONT': 'y',
                'CONFIG_RODAKOS_UI_ICON_FONT': 'y',
                'CONFIG_RODAKOS_UI_LARGE_ICON_FONT': 'y',
                'CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER': 'y',
                'CONFIG_RODAKOS_AUDIO_RECORDER': 'y',
                'CONFIG_RODAKOS_CAMERA_SETUP_QR': 'y',
                'CONFIG_RODAKOS_CAMERA_CALIBRATION': 'y',
                'CONFIG_RODAKOS_WAKE_AEC': 'y',
                'CONFIG_RODAKOS_WAKE_AGC': 'y',
                'CONFIG_RODAKOS_WAKE_CHIME': 'y',
                'CONFIG_RODAKOS_VOICE_LOCAL_WAKE': 'y',
                'CONFIG_RODAKOS_VOICE_DIAGNOSTICS': 'y',
                'CONFIG_RODAKOS_VOICE_DUAL_MIC_DUCK': 'y',
                'CONFIG_RODAKOS_APP_ASSISTANT': 'y',
                'CONFIG_RODAKOS_APP_CALENDAR': 'y',
                'CONFIG_RODAKOS_APP_CAMERA': 'y',
                'CONFIG_RODAKOS_APP_CLOCK': 'y',
                'CONFIG_RODAKOS_APP_FILES': 'y',
                'CONFIG_RODAKOS_APP_GYRO': 'y',
                'CONFIG_RODAKOS_APP_MESSAGES': 'y',
                'CONFIG_RODAKOS_APP_MUSIC': 'y',
                'CONFIG_RODAKOS_APP_PHOTOS': 'y',
                'CONFIG_RODAKOS_APP_RECORDER': 'y',
                'CONFIG_RODAKOS_APP_SMART': 'y',
                'CONFIG_RODAKOS_APP_SYSTEM_INFO': 'y',
                'CONFIG_RODAKOS_APP_THEMES': 'y',
                'CONFIG_RODAKOS_APP_WOL': 'y',
            },
        )
        self.assertIn(
            'build_prop|RODAKOS_FEATURES_CSV|'
            'storage,usb_msc,jpeg_alloc,ui,appearance,motion,audio,voice,camera,rtc,apps',
            bigsmart_lines,
        )
        bigsmart_overlays = [line.split('|')[1] for line in bigsmart_lines if line.startswith('overlay|')]
        self.assertEqual(bigsmart_overlays, list(overlay_files))
        self.assertIn('apply|lodepng|lvgl__lvgl_COMPONENT_LIB', bigsmart_lines)
        self.assertIn('apply|cjson|espressif__cjson_COMPONENT_LIB', bigsmart_lines)

        # 2. Headless boards via build/rodakos_selected_board.cmake (with and without websocket).
        build_dir = self.root / 'build'
        build_dir.mkdir(exist_ok=True)
        self.generated.mkdir(parents=True, exist_ok=True)
        (self.generated / 'board_manager.defaults').write_text('# fixture\n', encoding='utf-8')

        for board_name, meta in HEADLESS_BOARDS.items():
            (build_dir / 'rodakos_selected_board.cmake').write_text(
                f'set(RODAKOS_BOARD "{board_name}" CACHE STRING "" FORCE)\n'
                f'set(IDF_TARGET "{meta["chip"]}" CACHE STRING "" FORCE)\n'
                'set(RODAKOS_SELECTED_SDKCONFIG_DEFAULTS\n'
                f'    "{self.root.as_posix()}/sdkconfig.defaults.headless"\n'
                f'    "{self.board_dir(board_name).as_posix()}/sdkconfig.defaults.board"\n'
                ')\n',
                encoding='utf-8',
            )
            headless_config = {
                'CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT': '',
                'CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING': 'y',
                'CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING': 'y',
                'CONFIG_RODAKOS_IOT_DRIVER_AHT20': 'y',
                'CONFIG_RODAKOS_IOT_DRIVER_SHT3X': 'y',
                'CONFIG_RODAKOS_IOT_DRIVER_RELAY': 'y',
                'CONFIG_RODAKOS_IOT_DRIVER_SSD1306': 'y',
                'CONFIG_RODAKOS_IOT_ACTUATOR_HUB': 'y',
                'CONFIG_RODAKOS_IOT_STATUS_LED': 'y',
            }
            with_ws = run_case(
                'espressif__mqtt;espressif__cjson;espressif__esp_websocket_client;rodakos_iot_kit',
                headless_config,
            )
            self.assertEqual(
                [line.split('|')[1] for line in with_ws if line.startswith('overlay|')],
                ['mqtt_event_patch.cmake', 'websocket_redirect_patch.cmake', 'cjson_patch.cmake'],
            )
            self.assertIn('apply|cjson|espressif__cjson_COMPONENT_LIB', with_ws)
            self.assertNotIn('apply|lodepng|lvgl__lvgl_COMPONENT_LIB', with_ws)
            project_line = next(line for line in with_ws if line.startswith('project|'))
            self.assertIn(f'|{board_name}|{meta["chip"]}|', project_line)
            self.assertIn('board_manager.defaults', project_line)
            self.assertIn('sdkconfig.defaults.headless', project_line)
            self.assertNotIn(f'{self.root.as_posix()}/sdkconfig.defaults;', project_line)

            without_ws = run_case('espressif__mqtt;espressif__cjson;rodakos_iot_kit', headless_config)
            self.assertEqual(
                [line.split('|')[1] for line in without_ws if line.startswith('overlay|')],
                ['mqtt_event_patch.cmake', 'cjson_patch.cmake'],
            )

    def test_generate_board_config_script_validation_logic(self):
        shell = self.find_powershell()
        if shell is None:
            self.skipTest('脚本参数校验测试需要 PowerShell (pwsh 或 powershell)')
        script = REPO_ROOT / 'generate_board_config.ps1'

        def invoke_ps(extra_args):
            cmd = [shell, '-NoLogo', '-NoProfile', '-NonInteractive']
            if Path(shell).stem.lower() == 'powershell':
                cmd.extend(['-ExecutionPolicy', 'Bypass'])
            cmd.extend(['-File', str(script), *extra_args])
            return subprocess.run(
                cmd,
                cwd=REPO_ROOT,
                capture_output=True,
                text=True,
                encoding='utf-8',
                errors='replace',
                timeout=30,
            )

        for board_name in ALL_BOARDS:
            res = invoke_ps(['-Board', board_name, '-ValidateOnly'])
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn(f"Validated board '{board_name}'", res.stdout)

            iso_res = invoke_ps(['-Board', board_name, '-Isolated', '-ValidateOnly'])
            self.assertEqual(iso_res.returncode, 0, iso_res.stdout + iso_res.stderr)
            self.assertIn(f"Validated board '{board_name}'", iso_res.stdout)
            self.assertIn('isolatedBuild=', iso_res.stdout)

        bad = invoke_ps(['-Board', 'invalid_board'])
        self.assertNotEqual(bad.returncode, 0)

    def test_board_json_single_source_of_truth_and_rodak_paths(self):
        required_keys = {
            'board',
            'vendor',
            'chip',
            'compiler',
            'profile',
            'headless',
            'product_key',
            'board_type',
            'device_name',
            'hardware_version',
            'ota_mode',
            'ota_target_slot',
            'console',
            'partition_file',
            'sdkconfig_defaults',
            'hal_requires',
        }
        boards_root = REPO_ROOT / 'components' / BOARD_COMPONENT / 'boards'
        discovered = {}
        for json_path in sorted(boards_root.glob('*/*/board.json')):
            meta = json.loads(json_path.read_text(encoding='utf-8'))
            self.assertTrue(required_keys.issubset(meta.keys()), f'{json_path}: missing keys')
            board_name = meta['board']
            discovered[board_name] = meta
            board_info = yaml.safe_load((json_path.parent / 'board_info.yaml').read_text(encoding='utf-8'))
            self.assertEqual(board_info['board'], board_name)
            self.assertEqual(board_info['chip'], meta['chip'])
            self.assertTrue((REPO_ROOT / meta['partition_file']).is_file())
            self.assertTrue(meta['sdkconfig_defaults'])
            for rel_default in meta['sdkconfig_defaults']:
                self.assertTrue((REPO_ROOT / rel_default).is_file(), rel_default)
            self.assertIn('esp_board_manager', meta['hal_requires'])
        self.assertEqual(set(discovered.keys()), set(ALL_BOARDS))

        if str(REPO_ROOT / 'tools') not in sys.path:
            sys.path.insert(0, str(REPO_ROOT / 'tools'))
        rodak_paths = importlib.import_module('rodak_paths')
        self.assertTrue(rodak_paths.THIRD_PARTY_CJSON_SOURCE.is_file())
        self.assertEqual(
            rodak_paths.resolve_source('third_party/cjson/cJSON.c').resolve(),
            (REPO_ROOT / 'third_party' / 'cjson' / 'cJSON.c').resolve(),
        )
        self.assertEqual(set(rodak_paths.list_boards()), set(ALL_BOARDS))

    def test_root_cmakelists_headless_excludes_and_isolated_lock(self):
        cmake = shutil.which('cmake')
        if cmake is None:
            self.skipTest('需要 cmake 以脚本模式验证根 CMakeLists.txt 隔离锁与组件排除')

        shutil.copyfile(REPO_ROOT / 'CMakeLists.txt', self.root / 'CMakeLists.txt')
        shutil.copyfile(REPO_ROOT / 'sdkconfig.defaults', self.root / 'sdkconfig.defaults')
        shutil.copyfile(REPO_ROOT / 'sdkconfig.defaults.headless', self.root / 'sdkconfig.defaults.headless')

        # Root CMakeLists.txt only adds module directories that exist next to it.
        for module_dir in (REPO_ROOT / 'rodakos_modules').iterdir():
            if module_dir.is_dir():
                (self.root / 'rodakos_modules' / module_dir.name).mkdir(parents=True, exist_ok=True)

        fake_idf = self.root / 'fake_idf'
        (fake_idf / 'tools' / 'cmake').mkdir(parents=True)
        (fake_idf / 'tools' / 'cmake' / 'project.cmake').write_text(
            r'''
set(PROJECT_DIR "${CMAKE_CURRENT_LIST_DIR}")
function(idf_build_set_property prop val)
    file(APPEND "${REPORT}" "build_prop|${prop}|${val}\n")
endfunction()
macro(project name)
    file(APPEND "${REPORT}" "exclude|${EXCLUDE_COMPONENTS}\n")
    file(APPEND "${REPORT}" "extra_dirs|${EXTRA_COMPONENT_DIRS}\n")
    file(APPEND "${REPORT}" "lock_var|${DEPENDENCIES_LOCK}\n")
endmacro()
function(idf_build_get_property out_var prop)
    if(prop STREQUAL "PYTHON")
        set(${out_var} "python3" PARENT_SCOPE)
    elseif(prop STREQUAL "BUILD_COMPONENTS")
        set(${out_var} "${FAKE_BUILD_COMPONENTS}" PARENT_SCOPE)
    elseif(prop STREQUAL "SDKCONFIG_CMAKE")
        set(${out_var} "${FAKE_SDKCONFIG_CMAKE}" PARENT_SCOPE)
    endif()
endfunction()
function(idf_component_get_property out_var comp prop)
    set(${out_var} "${comp}_${prop}" PARENT_SCOPE)
endfunction()
function(target_compile_definitions target scope def)
endfunction()
''',
            encoding='utf-8',
        )
        cmake_dir = self.root / 'cmake'
        cmake_dir.mkdir(exist_ok=True)
        (cmake_dir / 'mqtt_event_patch.cmake').write_text('\n', encoding='utf-8')
        (cmake_dir / 'cjson_patch.cmake').write_text(
            'function(rodak_apply_cjson_patch target dir root py)\n'
            '    cmake_parse_arguments(PARSE_ARGV 4 arg "" "VENDORED;LOCK_FILE" "")\n'
            '    file(APPEND "${REPORT}" "cjson_lock|${arg_LOCK_FILE}\n")\n'
            'endfunction()\n',
            encoding='utf-8',
        )

        build_dir = self.root / 'build' / 'rymcu_esp32s3_devkitc_1'
        build_dir.mkdir(parents=True, exist_ok=True)
        iso_lock = (build_dir / 'dependencies.lock').as_posix()
        (build_dir / 'rodakos_selected_board.cmake').write_text(
            'set(RODAKOS_BOARD "rymcu_esp32s3_devkitc_1" CACHE STRING "" FORCE)\n'
            'set(IDF_TARGET "esp32s3" CACHE STRING "" FORCE)\n'
            f'set(RODAKOS_DEPENDENCIES_LOCK "{iso_lock}" CACHE FILEPATH "" FORCE)\n',
            encoding='utf-8',
        )

        runner = self.root / 'run_isolated_cmake.cmake'
        runner.write_text(
            'file(WRITE "${REPORT}" "")\n'
            f'set(CMAKE_BINARY_DIR "{build_dir.as_posix()}")\n'
            'include("${PROJECT_ROOT}/CMakeLists.txt")\n',
            encoding='utf-8',
        )
        report = self.root / 'isolated_report.txt'
        sdkconfig_cmake = build_dir / 'config' / 'sdkconfig.cmake'
        sdkconfig_cmake.parent.mkdir(parents=True)
        sdkconfig_cmake.write_text(kconfgen_cmake({
            'CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT': '',
            'CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING': 'y',
            'CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING': 'y',
            'CONFIG_RODAKOS_IOT_DRIVER_AHT20': 'y',
            'CONFIG_RODAKOS_IOT_DRIVER_SHT3X': 'y',
            'CONFIG_RODAKOS_IOT_DRIVER_RELAY': 'y',
            'CONFIG_RODAKOS_IOT_DRIVER_SSD1306': 'y',
            'CONFIG_RODAKOS_IOT_ACTUATOR_HUB': 'y',
            'CONFIG_RODAKOS_IOT_STATUS_LED': 'y',
        }), encoding='utf-8')
        build_components = ';'.join(
            (*ROOT_CORE_COMPONENTS, 'espressif__mqtt', 'espressif__cjson', 'rodakos_iot_kit'))
        env = os.environ.copy()
        env['IDF_PATH'] = fake_idf.as_posix()
        result = subprocess.run(
            [
                cmake,
                f'-DPROJECT_ROOT={self.root.as_posix()}',
                f'-DREPORT={report.as_posix()}',
                f'-DFAKE_BUILD_COMPONENTS={build_components}',
                f'-DFAKE_SDKCONFIG_CMAKE={sdkconfig_cmake.as_posix()}',
                '-P',
                str(runner),
            ],
            cwd=self.root,
            env=env,
            capture_output=True,
            text=True,
            encoding='utf-8',
            timeout=30,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        lines = report.read_text(encoding='utf-8').splitlines()
        exclude_line = next(line for line in lines if line.startswith('exclude|'))
        for comp in ('esp_peer', 'quirc', 'rodak_appearance', 'rodakos_fonts'):
            self.assertIn(comp, exclude_line)
        self.assertIn(f'lock_var|{iso_lock}', lines)
        self.assertIn(f'build_prop|DEPENDENCIES_LOCK|{iso_lock}', lines)
        self.assertIn(f'cjson_lock|{iso_lock}', lines)
        extra_line = next(line for line in lines if line.startswith('extra_dirs|'))
        self.assertIn('rodakos_modules/rodakos_iot_kit', extra_line)
        for forbidden_mod in ('rodakos_ui', 'rodakos_voice', 'rodakos_camera', 'rodakos_rtc', 'rodakos_usb_msc', 'esp_peer', 'quirc', 'rodak_appearance', 'rodakos_fonts'):
            self.assertNotIn(forbidden_mod, extra_line)


    def test_early_expansion_works_with_external_cmake_source_dir_and_release_tests(self):
        cmake = shutil.which('cmake')
        if cmake is None:
            self.skipTest('需要 cmake 以脚本模式模拟 ESP-IDF early expansion')

        # Simulate ESP-IDF component_get_requirements.cmake where CMAKE_SOURCE_DIR points to
        # $IDF_PATH/tools/cmake/scripts (NOT the repository root!).
        fake_scripts_dir = self.root / 'fake_idf_scripts'
        fake_scripts_dir.mkdir(parents=True, exist_ok=True)
        report = self.root / 'early_expansion_report.txt'
        harness = fake_scripts_dir / 'early_expansion.cmake'
        harness.write_text(
            r'''
cmake_minimum_required(VERSION 3.16)
set(CMAKE_BUILD_EARLY_EXPANSION 1)
file(WRITE "${REPORT}" "")
function(idf_build_get_property out_var prop)
    if(prop STREQUAL "RODAKOS_BOARD")
        set(${out_var} "${PROP_BOARD}" PARENT_SCOPE)
    elseif(prop STREQUAL "RODAKOS_BOARD_JSON")
        set(${out_var} "${PROP_BOARD_JSON}" PARENT_SCOPE)
    elseif(prop STREQUAL "RODAKOS_HEADLESS")
        set(${out_var} "${PROP_HEADLESS}" PARENT_SCOPE)
    elseif(prop STREQUAL "RODAKOS_FEATURES_CSV")
        set(${out_var} "${PROP_FEATURES}" PARENT_SCOPE)
    elseif(prop STREQUAL "RODAKOS_RELEASE_TESTS")
        set(${out_var} "${PROP_RELEASE_TESTS}" PARENT_SCOPE)
    else()
        set(${out_var} "NOTFOUND" PARENT_SCOPE)
    endif()
endfunction()
macro(idf_component_register)
    cmake_parse_arguments(ARG "WHOLE_ARCHIVE" "" "SRCS;INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES;LDFRAGMENTS" ${ARGN})
    string(REPLACE ";" "," req_csv "${ARG_REQUIRES}")
    file(APPEND "${REPORT}" "${COMPONENT_NAME}|${req_csv}\n")
    return()
endmacro()

function(eval_comp name dir)
    set(COMPONENT_NAME "${name}")
    set(COMPONENT_DIR "${dir}")
    include("${dir}/CMakeLists.txt")
endfunction()

eval_comp(rodakos_hal_boards "${REPO_ROOT}/components/rodakos_hal_boards")
eval_comp(rodakos_core "${REPO_ROOT}/components/rodakos_core")
eval_comp(rodakos_cloud "${REPO_ROOT}/components/rodakos_cloud")
eval_comp(rodakos_rtc "${REPO_ROOT}/rodakos_modules/rodakos_rtc")
eval_comp(rodakos_voice "${REPO_ROOT}/rodakos_modules/rodakos_voice")
eval_comp(main "${REPO_ROOT}/main")
''',
            encoding='utf-8',
        )

        def run_early(board_name, headless, features, release_tests='OFF', board_json_override=None, expect_ok=True):
            board_json = (
                board_json_override
                if board_json_override is not None
                else (REPO_ROOT / 'components' / BOARD_COMPONENT / 'boards' / 'rymcu' / board_name / 'board.json').as_posix()
            )
            res = subprocess.run(
                [
                    cmake,
                    f'-DREPO_ROOT={REPO_ROOT.as_posix()}',
                    f'-DREPORT={report.as_posix()}',
                    f'-DPROP_BOARD={board_name}',
                    f'-DPROP_BOARD_JSON={board_json}',
                    f'-DPROP_HEADLESS={"ON" if headless else "OFF"}',
                    f'-DPROP_FEATURES={features}',
                    f'-DPROP_RELEASE_TESTS={release_tests}',
                    '-P',
                    str(harness),
                ],
                cwd=fake_scripts_dir,
                capture_output=True,
                text=True,
                encoding='utf-8',
                timeout=30,
            )
            if not expect_ok:
                self.assertNotEqual(res.returncode, 0)
                return res.stdout + res.stderr
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            out = {}
            for line in report.read_text(encoding='utf-8').splitlines():
                cname, reqs = line.split('|', 1)
                out[cname] = [r for r in reqs.split(',') if r]
            return out

        # 1. BigSmart normal (comma-serialized RODAKOS_FEATURES matching root CMakeLists.txt) vs RELEASE_TESTS=ON vs trimmed
        bs_normal = run_early('rymcu_bigsmart', False, 'storage,usb_msc,jpeg_alloc,ui,audio,voice,camera,rtc,apps', 'OFF')
        self.assertNotIn('rodakos_release_diag', bs_normal['main'])
        self.assertIn('rodakos_camera', bs_normal['main'])
        self.assertIn('rodakos_ui', bs_normal['rodakos_rtc'])
        self.assertIn('esp_driver_usb_serial_jtag', bs_normal['rodakos_cloud'])

        bs_rel = run_early('rymcu_bigsmart', False, 'storage,usb_msc,jpeg_alloc,ui,audio,voice,camera,rtc,apps', 'ON')
        self.assertIn('rodakos_release_diag', bs_rel['main'])

        bs_trimmed = run_early('rymcu_bigsmart', False, 'storage,jpeg_alloc,camera,rtc', 'OFF')
        self.assertNotIn('rodakos_ui', bs_trimmed['main'])
        self.assertNotIn('rodakos_ui', bs_trimmed['rodakos_rtc'])
        self.assertIn('rodakos_camera', bs_trimmed['main'])

        # 2. All 3 headless boards in early expansion
        for hb in HEADLESS_BOARDS:
            hb_reqs = run_early(hb, True, 'iot_kit', 'OFF')
            self.assertEqual(hb_reqs['main'], ['rodakos_core', 'rodakos_cloud', 'rodakos_iot_kit'])
            self.assertEqual(hb_reqs['rodakos_hal_boards'], ['esp_board_manager', 'driver'])
        # esp32 classic UART console must omit esp_driver_usb_serial_jtag
        esp32_reqs = run_early('rymcu_esp32_devkitc', True, 'iot_kit', 'OFF')
        self.assertNotIn('esp_driver_usb_serial_jtag', esp32_reqs['rodakos_cloud'])

        # 3. Missing RODAKOS_BOARD_JSON must fail loudly rather than silently falling back to BigSmart
        err_out = run_early('rymcu_esp32_devkitc', True, 'iot_kit', 'OFF', board_json_override='NOTFOUND', expect_ok=False)
        self.assertIn('RODAKOS_BOARD_JSON build property is missing or invalid', err_out)

    def test_rodak_sources_cmake_nested_scope_isolation(self):
        cmake = shutil.which('cmake')
        if cmake is None:
            self.skipTest('需要 cmake 验证 rodak_sources.cmake 嵌套作用域')

        # Simulate ui_shared_lvgl including rodak_sources.cmake inside one child scope first,
        # and then resolving relocated rodakos_fonts + vendored cJSON variables in a sibling scope.
        src_dir = self.root / 'nested_sources_test'
        child_a = src_dir / 'child_a'
        child_b = src_dir / 'child_b'
        bld_dir = self.root / 'nested_sources_build'
        child_a.mkdir(parents=True)
        child_b.mkdir(parents=True)
        report = self.root / 'nested_sources_report.txt'

        rodak_sources_cmake = (REPO_ROOT / 'tests' / 'cmake' / 'rodak_sources.cmake').as_posix()
        (src_dir / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.16)\n'
            'project(nested_rodak_sources LANGUAGES NONE)\n'
            'add_subdirectory(child_a)\n'
            'add_subdirectory(child_b)\n',
            encoding='utf-8',
        )
        (child_a / 'CMakeLists.txt').write_text(
            f'include("{rodak_sources_cmake}")\n'
            'rodak_resolve_source(a_src "main/phone_os/task-retirement.cc")\n',
            encoding='utf-8',
        )
        (child_b / 'CMakeLists.txt').write_text(
            f'include("{rodak_sources_cmake}")\n'
            'rodak_resolve_source(font_src "components/rodakos_fonts/src/rodakos_icons_20_4.c")\n'
            'rodak_resolve_include_dirs(inc_dirs MAIN FONTS APPEARANCE CJSON)\n'
            f'file(WRITE "{report.as_posix()}" "${{font_src}}\\n${{RODAK_THIRD_PARTY_CJSON_SOURCE}}\\n")\n',
            encoding='utf-8',
        )

        res = subprocess.run(
            [cmake, '-S', str(src_dir), '-B', str(bld_dir)],
            capture_output=True,
            text=True,
            encoding='utf-8',
            timeout=30,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        lines = report.read_text(encoding='utf-8').splitlines()
        self.assertEqual(
            Path(lines[0]).resolve(),
            (REPO_ROOT / 'rodakos_modules' / 'rodakos_fonts' / 'src' / 'rodakos_icons_20_4.c').resolve(),
        )
        self.assertEqual(
            Path(lines[1]).resolve(),
            (REPO_ROOT / 'third_party' / 'cjson' / 'cJSON.c').resolve(),
        )

    def test_env_display_node_board_amend_and_gen_skip_generation(self):
        amend_src = REPO_ROOT / 'products' / 'env_display_node' / 'amend'
        self.assertTrue((amend_src / 'board_amend.yaml').is_file())
        amend_copy = self.root / 'products' / 'env_display_node' / 'amend'
        shutil.copytree(amend_src, amend_copy)

        resources = self.root / 'board manager resources'
        with contextlib.redirect_stdout(io.StringIO()):
            amended_gen = BoardConfigGenerator(
                resources, project_dir=str(self.root), amend_dir=str(amend_copy)
            )
        s3_board = self.board_dir('rymcu_esp32s3_devkitc_1')
        self.assertTrue(amended_gen.resolve_amend_path(str(s3_board)))

        amended_gen.clear_gen_bmgr_codes_directory(str(self.root))
        periphs_dict, periph_map, periph_types = amended_gen.process_peripherals(
            str(s3_board / 'board_peripherals.yaml')
        )
        dev_types, dev_subtypes = amended_gen.process_devices(
            str(s3_board / 'board_devices.yaml'), periphs_dict, periph_map, str(s3_board)
        )
        amended_gen.write_board_info(str(s3_board), out_path=str(self.generated / 'gen_board_info.c'))
        amended_gen.sdkconfig_manager.generate_board_manager_defaults(
            board_path=str(s3_board),
            project_path=str(self.root),
            board_name='rymcu_esp32s3_devkitc_1',
            chip_name='esp32s3',
            output_file=str(self.generated / 'board_manager.defaults'),
            device_types=dev_types,
            peripheral_types=periph_types,
            device_subtypes=dev_subtypes,
        )
        deps = amended_gen.dependency_manager.extract_device_dependencies(
            str(s3_board / 'board_devices.yaml'), amend_plan=amended_gen.amend_plan
        )
        self.assertTrue(
            amended_gen.setup_gen_bmgr_codes_component(
                str(self.root), str(s3_board), deps, 'rymcu_esp32s3_devkitc_1'
            )
        )

        periph_c = (self.generated / 'gen_board_periph_config.c').read_text(encoding='utf-8')
        device_c = (self.generated / 'gen_board_device_config.c').read_text(encoding='utf-8')
        defaults_txt = (self.generated / 'board_manager.defaults').read_text(encoding='utf-8')
        self.assertIn('.name = "i2c_master"', periph_c)
        self.assertIn('.name = "spi_display"', periph_c)
        self.assertIn('.name = "ledc_backlight"', periph_c)
        self.assertIn('.name = "display_lcd"', device_c)
        self.assertIn('.chip = "st7789"', device_c)
        self.assertIn('.name = "lcd_brightness"', device_c)
        self.assertIn('.name = "rgb_light"', device_c)
        self.assertIn('CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT=y', defaults_txt)
        self.assertIn('CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_SPI_SUPPORT=y', defaults_txt)
        # The amended display adds no touch or expander, so the HAL GT911 pin stays unselected.
        self.assertNotIn('CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT=y', defaults_txt)
        self.assertNotIn('CONFIG_ESP_BOARD_DEV_GPIO_EXPANDER_SUPPORT=y', defaults_txt)
        self.assertFalse({'esp_io_expander_pca9557', 'espressif/esp_lcd_touch_gt911'} & set(deps), deps)

        # Verify gen_skip: true removes a base board device cleanly.
        skip_amend = self.root / 'skip_amend'
        skip_amend.mkdir(parents=True)
        (skip_amend / 'board_amend.yaml').write_text(
            'version: "1.0"\napply:\n  - skip_rgb.yaml\n', encoding='utf-8'
        )
        (skip_amend / 'skip_rgb.yaml').write_text(
            'devices:\n  - name: rgb_light\n    gen_skip: true\n', encoding='utf-8'
        )
        with contextlib.redirect_stdout(io.StringIO()):
            skip_gen = BoardConfigGenerator(
                resources, project_dir=str(self.root), amend_dir=str(skip_amend)
            )
        self.assertTrue(skip_gen.resolve_amend_path(str(s3_board)))
        skip_gen.clear_gen_bmgr_codes_directory(str(self.root))
        p_dict, p_map, _ = skip_gen.process_peripherals(str(s3_board / 'board_peripherals.yaml'))
        skip_gen.process_devices(str(s3_board / 'board_devices.yaml'), p_dict, p_map, str(s3_board))
        skipped_device_c = (self.generated / 'gen_board_device_config.c').read_text(encoding='utf-8')
        self.assertNotIn('.name = "rgb_light"', skipped_device_c)
        self.assertIn('.name = "boot_button"', skipped_device_c)

        # Windows PowerShell 5.1 requires UTF-8 BOM on .ps1 scripts containing Chinese text.
        for script_name in ('build_rodakos.ps1', 'fix_gen_paths.ps1', 'generate_board_config.ps1'):
            raw = (REPO_ROOT / script_name).read_bytes()
            self.assertTrue(raw.startswith(b'\xef\xbb\xbf'), f'{script_name} is missing UTF-8 BOM')


if __name__ == '__main__':
    unittest.main()
