import { SITE_LINKS } from '~/config/links'
import type { LandingCopy } from '~/types/landing'

export const LANDING_COPY_EN: LandingCopy = {
  meta: {
    title: 'RodakOS — Open-source ESP32 firmware you can tailor to your board',
    description:
      'Build sensor nodes, compact displays and the BigSmart touchscreen from one codebase. Compare firmware sizes and build commands for ESP32, ESP32-C3 and ESP32-S3.'
  },
  nav: {
    links: [
      { label: 'Features', to: '/#highlights', hash: '#highlights' },
      { label: 'Apps', to: '/#apps-shell', hash: '#apps-shell' },
      { label: 'Voice', to: '/#voice', hash: '#voice' },
      { label: 'Hardware', to: '/#hardware', hash: '#hardware' },
      { label: 'Build', to: '/#build-flash', hash: '#build-flash' }
    ],
    docsLabel: 'Docs',
    protocolsLabel: 'Protocol Lab',
    githubCta: 'GitHub',
    searchLabel: 'Search docs',
    localeToggleLabel: '中文'
  },
  hero: {
    badge: 'ESP32 · ESP32-C3 · ESP32-S3',
    titleLine1: 'One codebase.',
    titleLine2: 'Build for your board.',
    description:
      'Start with a sensor node, add a small display or build a BigSmart touchscreen with voice and camera support. RodakOS compiles the features you choose for each device.',
    primaryCta: 'Compare builds',
    secondaryCta: 'GitHub',
    docsCta: 'Quick start',
    hint: 'Open source · ESP-IDF 6.0.2 · 4 boards · 3 sample products',
    previewTabs: [
      {
        id: 'home',
        label: 'Home',
        icon: 'i-lucide-layout-grid',
        title: 'BigSmart home screen',
        alt: 'Simulated 320×240 render of the RodakOS Home screen showing category-gradient Ionicons tiles, top status bar, and page dots.',
        caption: 'Swipe between pages, tap an app and press BOOT to return home.',
        darkSrc: 'screenshots/home-dark.webp',
        lightSrc: 'screenshots/home-light.webp',
        supportsFirmwareThemes: true
      },
      {
        id: 'voice-caption',
        label: 'Captions',
        icon: 'i-lucide-captions',
        title: 'Voice captions',
        alt: 'Simulated 320×240 render of the RodakOS Home screen with the Shell-owned smoked-glass bottom voice caption bar on lv_layer_top().',
        caption: 'Captions follow the reply. Screen sharing hides them.',
        darkSrc: 'screenshots/voice-caption-dark.webp',
        lightSrc: 'screenshots/voice-caption-light.webp'
      },
      {
        id: 'calendar',
        label: 'Calendar',
        icon: 'i-lucide-calendar-days',
        title: 'Offline calendar',
        alt: 'Simulated 320×240 render of the RodakOS month calendar showing Gregorian dates paired with 12 px lunar dates in every cell.',
        caption: 'Swipe to change months. Tap a date for lunar dates and holidays.',
        darkSrc: 'screenshots/calendar-dark.webp',
        lightSrc: 'screenshots/calendar-light.webp'
      },
      {
        id: 'gyro',
        label: 'Level',
        icon: 'i-lucide-compass',
        title: 'Bubble level',
        alt: 'Simulated 320×240 render of the RodakOS Gyro app with a circular bubble canvas on the left and roll, pitch, yaw readouts plus zero and freeze controls on the right.',
        caption: 'Set a reference angle, then freeze the reading to compare surfaces.',
        darkSrc: 'screenshots/gyro-dark.webp',
        lightSrc: 'screenshots/gyro-light.webp'
      },
      {
        id: 'smart',
        label: 'Lights',
        icon: 'i-lucide-lightbulb',
        title: 'Onboard lights',
        alt: 'Simulated 320×240 render of the RodakOS Smart lighting overview showing multiple room lights, brightness, and toggles.',
        caption: 'Drag to dim the light. Choose the next color while the light is off.',
        darkSrc: 'screenshots/smart-dark.webp',
        lightSrc: 'screenshots/smart-light.webp'
      },
      {
        id: 'themes',
        label: 'Themes',
        icon: 'i-lucide-palette',
        title: 'Themes and wallpaper',
        alt: 'Simulated 320×240 render of the RodakOS Themes app displaying built-in presets, appearance pack status, and publisher trust controls.',
        caption: 'Try four color presets. Confirm the publisher on the device before installing a package.',
        darkSrc: 'screenshots/themes-dark.webp',
        lightSrc: 'screenshots/themes-light.webp'
      }
    ],
    showcase: {
      realRenderBadge: 'Demo',
      demoDataNote: 'Try the BigSmart controls in your browser. The demo uses sample data.',
      themeLabel: 'Theme',
      themeNames: {
        dark: 'Dark',
        light: 'Light',
        blue: 'Blue',
        green: 'Green'
      },
      expandLabel: 'Full screen',
      zoomInLabel: 'Zoom 1:1',
      fitLabel: 'Fit Window',
      closeLabel: 'Close',
      mobileHint: 'Tap icons directly or open fullscreen interactive mode',
      prevSlideLabel: 'Previous screen',
      nextSlideLabel: 'Next screen',
      carouselHint: 'Tap an app icon to try it.'
    }
  },
  highlights: {
    headline: 'Compile-time feature selection',
    title: 'From a sensor node to a touchscreen',
    description: 'Show the same readings on a monochrome OLED with a small buffer or on a color ST7789 with LVGL widgets. Select a configuration to compare image sizes and OTA space.',
    profiles: {
      headless: {
        title: 'Sensor node',
        description: 'Report temperature and humidity over MQTT with an AHT20 or SHT3x. Skip LVGL, speech recognition, camera and WebRTC.'
      },
      oled: {
        title: 'OLED and button',
        description: 'Drive a 128×64 SSD1306 with a 1 KiB framebuffer and no LVGL. Press the button to change pages, switch units or reset the counter.'
      },
      display: {
        title: 'Color display',
        description: 'Show readings and connection status on a 240×240 ST7789. Keep LVGL and omit the launcher, themes, motion sensor and CJK font. No PSRAM required.'
      },
      bigsmart: {
        title: 'BigSmart',
        description: 'Run 16 apps on a 320×240 touchscreen with local wake, camera and screen sharing. Staging updates on SD leaves room for one large app slot.'
      }
    },
    board: 'Choose a sensor board or product',
    used: 'Image',
    free: 'Free per app slot',
    stageA: 'Choose features in board.json or product.json. The OLED example uses iot_kit alone. The color display adds ui. Both omit the launcher, voice and camera.',
    stageB: 'Choose drivers and fonts in Kconfig. If you only use AHT20, disable SHT3x. Configuration stops if a product claims a sensor but disables both drivers.',
    guide: 'Explore all 12 features (中文)',
    evidence: 'Build results for all 7 targets · Hardware checks pending',
    peripherals: 'Wiring and button examples (中文)',
    warning: 'Run in PowerShell at the repo root. The script clears the target build directory. Save a copy of the root sdkconfig before switching boards. These commands only build firmware.',
    bigsmartWarning: 'Run in PowerShell at the repository root. This clears all of build/, including other targets and packages. Back up any files you need and the root sdkconfig first. This command only builds firmware.'
  },
  appsShell: {
    headline: 'BigSmart · Touchscreen',
    title: 'Explore 16 built-in apps',
    description:
      'Check the calendar, take photos, record audio and play music offline. Connect to Rodak for voice chat, notices and reminders.',
    access: { local: 'Local', lan: 'LAN', rodak: 'Rodak' },
    features: [
      {
        icon: 'i-lucide-panels-top-left',
        title: 'Organize the home screen',
        description:
          'Arrange apps in folders across up to eight pages. Only the current page and its neighbors keep their widgets.'
      },
      {
        icon: 'i-lucide-hand',
        title: 'Swipe down for controls',
        description: 'Adjust brightness or lock the screen. Close Control Center to return to the same app.'
      },
      {
        icon: 'i-lucide-sliders-horizontal',
        title: 'Customize the IO10 key',
        description:
          'Press once for Control Center, twice for lights or hold to lock. Change these shortcuts in Settings.'
      }
    ],
    categories: [
      {
        id: 'system',
        label: 'System & Shell',
        icon: 'i-lucide-layout-grid',
        sceneId: 'home-page2',
        screenTitle: 'Home · Page 2',
        screenCaption: 'Open Themes to change the home screen palette.',
        screenAlt: 'Second page of the launcher',
        darkSrc: 'screenshots/home-page2-dark.webp',
        note: 'Press BOOT to return home. Locking the screen or opening controls keeps your app open.',
        apps: [
          {
            id: 'home',
            name: 'Home Launcher',
            icon: 'i-lucide-home',
            slotColor: '#5A6E8C',
            summary: 'Organize apps in folders and tap the dot for unread messages.',
            access: 'local'
          },
          {
            id: 'settings',
            name: 'Settings',
            icon: 'i-lucide-settings',
            slotColor: '#5A6E8C',
            summary: 'Configure Wi-Fi, brightness and USB disk mode.',
            access: 'local'
          },
          {
            id: 'themes',
            name: 'Themes',
            icon: 'i-lucide-palette',
            slotColor: '#5A6E8C',
            summary: 'Choose a palette, preview packages and confirm publishers.',
            access: 'local'
          },
          {
            id: 'system',
            name: 'System Info',
            icon: 'i-lucide-info',
            slotColor: '#5A6E8C',
            summary: 'Check firmware, network, memory and storage.',
            access: 'local'
          }
        ]
      },
      {
        id: 'voice-smart',
        label: 'Voice & Smart',
        icon: 'i-lucide-sparkles',
        sceneId: 'assistant',
        screenTitle: 'Voice assistant',
        screenCaption: 'Check wake and connection status. Local wake can stay active after you leave the app.',
        screenAlt: 'Assistant connection status',
        darkSrc: 'screenshots/assistant-dark.webp',
        note:
          'Control the onboard light locally. Wake-on-LAN requires Wi-Fi. Voice chat and messages require Rodak.',
        apps: [
          {
            id: 'assistant',
            name: 'Assistant',
            icon: 'i-lucide-message-circle',
            slotColor: '#23919F',
            summary: 'Manage local wake and check the Rodak connection.',
            access: 'rodak'
          },
          {
            id: 'smart',
            name: 'Smart Lights',
            icon: 'i-lucide-lightbulb',
            slotColor: '#23919F',
            summary: 'Set the onboard light color and brightness. Sync changes over MQTT.',
            access: 'local'
          },
          {
            id: 'messages',
            name: 'Messages Inbox',
            icon: 'i-lucide-bell',
            slotColor: '#C23A6E',
            summary: 'Complete a task or snooze for 10, 30 or 60 minutes. Screen sharing hides message text.',
            access: 'rodak'
          },
          {
            id: 'wol',
            name: 'Wake (WoL)',
            icon: 'i-lucide-power',
            slotColor: '#C23A6E',
            summary: 'Save up to eight hosts and send wake packets over Wi-Fi.',
            access: 'lan'
          }
        ]
      },
      {
        id: 'media',
        label: 'Media',
        icon: 'i-lucide-disc-3',
        sceneId: 'recorder',
        screenTitle: 'Recorder',
        screenCaption: 'Watch input levels, then replay the latest recording.',
        screenAlt: 'Recording timer and level meter',
        darkSrc: 'screenshots/recorder-dark.webp',
        note: 'Save photos and recordings to a FAT-formatted microSD card.',
        apps: [
          {
            id: 'recorder',
            name: 'Recorder',
            icon: 'i-lucide-mic',
            slotColor: '#D0644E',
            summary: 'Monitor input levels, test the speaker and replay WAV recordings.',
            access: 'local'
          },
          {
            id: 'music',
            name: 'Music',
            icon: 'i-lucide-music',
            slotColor: '#D0644E',
            summary: 'Play MP3 and 16-bit PCM WAV files from /music.',
            access: 'local'
          },
          {
            id: 'camera',
            name: 'Camera',
            icon: 'i-lucide-camera',
            slotColor: '#D0644E',
            summary: 'Preview and capture photos with the GC0308 camera.',
            access: 'local'
          },
          {
            id: 'photos',
            name: 'Photos',
            icon: 'i-lucide-image',
            slotColor: '#B87A22',
            summary: 'Browse JPG, PNG and BMP files in /photos and /DCIM.',
            access: 'local'
          }
        ]
      },
      {
        id: 'tools',
        label: 'Utilities',
        icon: 'i-lucide-wrench',
        sceneId: 'calendar',
        screenTitle: 'Calendar',
        screenCaption: 'Tap a date to see lunar dates and holidays.',
        screenAlt: 'Month view',
        darkSrc: 'screenshots/calendar-dark.webp',
        lightSrc: 'screenshots/calendar-light.webp',
        note: 'The clock and calendar work offline. Time sync needs a reachable time server.',
        apps: [
          {
            id: 'calendar',
            name: 'Calendar',
            icon: 'i-lucide-calendar',
            slotColor: '#3D7DD3',
            summary: 'Check lunar dates, solar terms and holidays from 1900 to 2100.',
            access: 'local'
          },
          {
            id: 'gyro',
            name: 'Gyro Level',
            icon: 'i-lucide-compass',
            slotColor: '#3D7DD3',
            summary: 'Measure angles, set a reference and freeze a reading.',
            access: 'local'
          },
          {
            id: 'clock',
            name: 'Clock',
            icon: 'i-lucide-clock',
            slotColor: '#B87A22',
            summary: 'Read local time or sync with an SNTP server.',
            access: 'local'
          },
          {
            id: 'files',
            name: 'Files',
            icon: 'i-lucide-folder',
            slotColor: '#7A7068',
            summary: 'Browse the SD card, open images and manage files.',
            access: 'local'
          }
        ]
      }
    ]
  },
  voice: {
    headline: 'BigSmart · Voice and protocols',
    title: 'What happens after the wake word?',
    description:
      'BigSmart recognizes the wake word locally. During a conversation, Rodak receives audio and sends back speech and captions over an encrypted connection.',
    diagramBadge: 'Realtime voice v1',
    diagramNote: 'Rodak can also start a separate announcement. The voice socket stays closed while idle.',
    labCta: 'Try the lab',
    handbookCta: 'Protocol guide',
    stages: [
      {
        id: 'wake',
        step: '01',
        title: 'Wake',
        engine: 'ESP-SR MultiNet',
        metric: 'On device',
        icon: 'i-lucide-ear',
        summary: 'Enable local wake. Say “你好达克” and listen for the chime.',
        highlights: [
          'Echo cancellation and automatic gain control help detect the wake word.',
          'Open Assistant to check wake and connection status.'
        ]
      },
      {
        id: 'connect',
        step: '02',
        title: 'Connect',
        engine: 'WSS',
        metric: 'Server identity',
        icon: 'i-lucide-lock',
        summary: 'The device checks its token and verifies the server before opening a voice session.',
        highlights: [
          'The paired server can renew an expired token.',
          'The device stops any remote camera stream first.'
        ]
      },
      {
        id: 'duplex',
        step: '03',
        title: 'Interrupt',
        engine: 'RAV1',
        metric: 'Playback task',
        icon: 'i-lucide-audio-waveform',
        summary: 'The microphone keeps listening during playback so you can interrupt a reply.',
        highlights: [
          'A separate playback task keeps speaker writes off the uplink path.',
          'Ask a follow-up question or say “再见” to finish.'
        ]
      },
      {
        id: 'caption',
        step: '04',
        title: 'Captions',
        engine: 'output.caption',
        metric: 'Audio frames',
        icon: 'i-lucide-captions',
        summary: 'A bar shows progress, then advances captions as the device writes audio frames.',
        highlights: [
          'Read replies without leaving the current app.',
          'Locking, typing and screen sharing hide the captions.'
        ]
      },
      {
        id: 'announce',
        step: '05',
        title: 'Announce',
        engine: 'MQTT · voice.announce',
        metric: 'Host tested',
        icon: 'i-lucide-megaphone',
        summary:
          'Rodak can request playback without starting a conversation. The device acknowledges admission. Playback still needs a hardware test.',
        highlights: [
          'The session plays audio without opening the mic or waiting for a reply.',
          'A busy assistant keeps the newest request. Unclaimed requests expire after 30 seconds.'
        ]
      }
    ],
    cards: [
      {
        icon: 'i-lucide-network',
        title: 'Three channels',
        description:
          'HTTPS handles pairing, renewal and downloads. MQTTS carries commands and state. WSS streams audio.'
      },
      {
        icon: 'i-lucide-history',
        title: 'Repeated commands',
        description:
          'The device remembers up to 64 recent command results per server identity. A reboot or eviction can allow a command to run again.'
      },
      {
        icon: 'i-lucide-file-code-2',
        title: 'Try the protocols',
        description:
          'Inspect messages, decode RAV1 audio frames and verify an OTA signature in your browser. No board required.'
      }
    ]
  },
  hardware: {
    headline: 'BigSmart · Hardware and software',
    title: 'From board to desktop device',
    description: 'Explore the board, print the enclosure and connect the device to your computer or NAS.',
    projects: [
      {
        id: 'hardware',
        badge: 'Open Hardware',
        repoLabel: 'rymcu/BigSmart-Open',
        title: 'BigSmart-Open board',
        description:
          'The ESP32-S3 board combines a touchscreen, two microphones, a speaker, a camera, a motion sensor and an RGB light.',
        icon: 'i-lucide-circuit-board',
        to: SITE_LINKS.hardware,
        specs: [
          'ESP32-S3 · 16 MiB Flash / 8 MiB PSRAM',
          '320×240 ST7789 + GT911 Touch',
          'ES8311 + ES7210 Dual Mic & Speaker',
          'GC0308 DVP + QMI8658 + SDMMC'
        ],
        ctaLabel: 'Visit BigSmart-Open Repo'
      },
      {
        id: 'rodak',
        badge: 'Companion Workbench',
        repoLabel: 'rymcu/rodak-releases',
        title: 'Rodak for desktop and NAS',
        description:
          'Use USB to flash and provision BigSmart. Connect to Rodak for voice chat, appearance packages and remote display.',
        icon: 'i-lucide-monitor',
        to: SITE_LINKS.rodakReleases,
        specs: [
          'Windows Desktop + NAS Docker',
          'Visual USB Flashing & Trust Setup',
          '320×240 Appearance Studio',
          'WebRTC Screen Mirror & Touch'
        ],
        ctaLabel: 'Open Rodak Releases'
      }
    ],
    enclosureHeadline: 'BigSmart · Case and storage',
    enclosureTitle: 'Explore the enclosure and flash layout',
    enclosureDescription:
      'Rotate the 3D model to see how the parts fit. The hardware repository includes parametric source, STL and STEP files.',
    enclosureCta: 'Read Hardware & Enclosure Guide',
    enclosureFeatures: [
      {
        icon: 'i-lucide-box',
        title: 'Six printed parts and a 15° stand',
        description: 'The 106 × 86 × 33.2 mm case separates the microphone and speaker paths.'
      },
      {
        icon: 'i-lucide-wrench',
        title: 'Two screw sizes',
        description: 'Use 19 M2 and M3 screws. Edit params.py to adjust the model and export new files.'
      },
      {
        icon: 'i-lucide-hard-drive',
        title: 'Adapting another board',
        description:
          'Board definitions live in rodakos_hal_boards. Add a display to an existing board with board_amend.yaml in your product.'
      }
    ],
    partitionTitle: 'BigSmart flash layout',
    partitionBadge: '16 MiB · SD-Staged OTA',
    partitionSummary:
      'Recovery checks the update staged on SD before writing the app slot. Small partitions are enlarged for clarity.',
    partitions: [
      {
        name: 'sys',
        subType: 'nvs / otadata / phy_init / ota_state',
        offset: '0x9000',
        sizeLabel: '60 KiB',
        widthPercent: 8,
        colorClass: 'bg-slate-600',
        role: 'NVS settings, OTA boot selector, PHY init data, and isolated A/B OTA state journal.'
      },
      {
        name: 'recovery',
        subType: 'app / factory',
        offset: '0x20000',
        sizeLabel: '2.5 MiB',
        widthPercent: 20,
        colorClass: 'bg-amber-600',
        role: 'Independently built immutable factory Recovery — the only runtime allowed to rewrite ota_0.'
      },
      {
        name: 'app (ota_0)',
        subType: 'app / ota_0',
        offset: '0x2a0000',
        sizeLabel: '13.3125 MiB',
        widthPercent: 66,
        colorClass: 'bg-sky-600',
        role: 'Main RodakOS slot hosting all 16 apps, LVGL 9.3, CJK/icon subsets, and embedded MultiNet wake models.'
      },
      {
        name: 'core',
        subType: 'data / coredump',
        offset: '0xff0000',
        sizeLabel: '64 KiB',
        widthPercent: 6,
        colorClass: 'bg-rose-600',
        role: 'Crash coredump storage paired with LVGL trap-on-assert diagnostics.'
      }
    ],
    enclosureImageCaption:
      'Parametric exploded assembly and 15° desktop cradle render from BigSmart-Open/enclosure/v6_parametric (build123d B-rep verified).',
    enclosureImageAlt:
      'Exploded assembly and 15-degree desktop cradle render of the parametric build123d RodakOS enclosure.'
  },
  buildFlash: {
    headline: 'Build and flash',
    title: 'Choose your starting point',
    description:
      'Use Rodak with a matching BigSmart package. Use ESP-IDF 6.0.2 to change features or build for another board.',
    quickstart: {
      badge: 'Existing package',
      title: 'Set up BigSmart with Rodak',
      description:
        'Choose the serial port and firmware package in Rodak. Back up your data before the first migration to Recovery. It erases device settings.',
      icon: 'i-lucide-usb',
      highlights: [
        'Use the merged image for migration. Upload only the main app for later OTA updates.',
        'Configure Wi-Fi and server trust over USB.',
        'A connected BigSmart can also pair over the LAN with a six-digit code.'
      ],
      primaryLabel: 'Download Rodak Desktop',
      primaryTo: SITE_LINKS.rodakReleases,
      primaryExternal: true,
      secondaryLabel: 'Read Getting Started',
      secondaryTo: SITE_LINKS.docsStart
    },
    developer: {
      badge: 'Developer tools',
      title: 'Build from source',
      description:
        'Run from the repository root. BigSmart reserves the factory slot for Recovery. Never run root idf.py flash or idf.py app-flash for this layout.',
      icon: 'i-lucide-terminal',
      highlights: [
        'A clean build clears its output directory.',
        '4 MiB targets use Direct A/B updates.'
      ],
      primaryLabel: 'Read Build & Flash Guide',
      primaryTo: SITE_LINKS.docsFlash,
      secondaryLabel: 'Browse Source on GitHub',
      secondaryTo: SITE_LINKS.github,
      secondaryExternal: true
    },
    commandTabs: {
      firmwareLabel: 'Firmware',
      hostTestsLabel: 'Host tests',
      firmwareTitle: 'PowerShell · BigSmart',
      hostTestsTitle: 'WSL / Linux · app_model',
      firmwareCode: `. .\\activate_idf.ps1 -Version v6.0.2
.\\build_rodakos.ps1`,
      hostTestsCode: `cmake -S tests/app_model -B ~/.cache/rodakos-app-model -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build ~/.cache/rodakos-app-model
ctest --test-dir ~/.cache/rodakos-app-model --output-on-failure`,
      firmwareNote:
        'The default build clears build/ including other targets. Back up sdkconfig before switching boards. See the guide for signing, packaging and flashing.',
      hostTestsNote:
        'This runs the app model suite. The full regression also needs ESP-IDF 6.0.2 sources. See the build guide.'
    },
    copyLabel: 'Copy',
    copiedLabel: 'Copied',
    readinessTitle: 'Before production release',
    readinessBadge: 'Production release · NO_GO',
    readinessDesc:
      'V2.1 passed host tests and firmware builds. Hardware checks remain open. Earlier BigSmart results apply only to the packages tested.',
    readinessGates: [
      {
        issue: '#30',
        url: SITE_LINKS.issueSigning,
        label: 'Deploy the production signing root and test a signed OTA update'
      },
      {
        issue: '#29',
        url: SITE_LINKS.issuePowerCut,
        label: 'Cut power during download, SD writes and flash or NVS writes'
      },
      {
        issue: '#28',
        url: SITE_LINKS.issueSoak,
        label: 'Run a standard build for eight hours and check memory headroom'
      }
    ],
    readinessCta: 'View hardware results'
  },
  faq: {
    headline: 'FAQ',
    title: 'Boards, features and updates',
    description: 'Check hardware and network requirements before choosing a build.',
    items: [
      {
        label: 'What works offline on BigSmart?',
        icon: 'i-lucide-wifi-off',
        content:
          'The calendar, themes and onboard light work offline. Insert a FAT-formatted SD card for photos, recordings and music. Wake-on-LAN requires a local network. Voice chat, messages and screen sharing need Rodak.'
      },
      {
        label: 'Can a 4 MiB device have a screen?',
        icon: 'i-lucide-clipboard-check',
        content:
          'Yes. The env_display_node example drives a 240×240 ST7789 with an ESP32-S3. It enables iot_kit and ui, omits the CJK font and keeps two OTA slots. A 24-hour device run is pending.'
      },
      {
        label: 'Why use the BigSmart flash script?',
        icon: 'i-lucide-shield-alert',
        content:
          'The 2.5 MiB factory slot holds Recovery. For a routine update, flash_and_test.ps1 verifies the partition table and Recovery before writing otadata and ota_0.'
      },
      {
        label: 'Can I install apps from SD?',
        icon: 'i-lucide-package-x',
        content:
          'No. The build links apps into the firmware. Rebuild to add an app. Use SD for media, appearance packages and update files.'
      },
      {
        label: 'Which boards can I build for?',
        icon: 'i-lucide-circuit-board',
        content:
          'The repository includes BigSmart, ESP32-DevKitC, ESP32-C3-DevKitM-1 and ESP32-S3-DevKitC-1. Match the product to your board, display interface, wiring and PSRAM.'
      }
    ],
    ctaTitle: 'Start with a board',
    ctaDescription: 'Explore the sample builds or try the Rodak protocols in your browser.',
    primaryCta: 'Explore on GitHub',
    secondaryCta: 'Read Documentation',
    tertiaryCta: 'Open Protocol Lab'
  },
  footer: {
    tagline: 'Open-source ESP32 firmware for sensor nodes, small displays and BigSmart.',
    copyright: 'Copyright © 2026 RYMCU · RodakOS',
    columns: [
      {
        label: 'Get Started',
        children: [
          { label: 'Boards and features', to: SITE_LINKS.docsTrimming },
          { label: 'Introduction to RodakOS', to: SITE_LINKS.docsStart },
          { label: 'Build & Safe Flashing', to: SITE_LINKS.docsFlash },
          { label: 'BigSmart & 3D Enclosure', to: SITE_LINKS.docsHardware }
        ]
      },
      {
        label: 'Architecture & Protocols',
        children: [
          { label: 'Layers & Boot Order', to: SITE_LINKS.docsArchitecture },
          { label: 'Protocols Overview', to: SITE_LINKS.docsProtocols },
          { label: 'Protocol handbook', to: SITE_LINKS.docsHandbook },
          { label: 'Interactive Protocol Lab', to: SITE_LINKS.protocolsLabPath }
        ]
      },
      {
        label: 'Ecosystem & Repos',
        children: [
          { label: 'RodakOS on GitHub', to: SITE_LINKS.github, target: '_blank' },
          { label: 'BigSmart-Open Hardware', to: SITE_LINKS.hardware, target: '_blank' },
          { label: 'Rodak Desktop & NAS', to: SITE_LINKS.rodakReleases, target: '_blank' }
        ]
      }
    ]
  }
}
