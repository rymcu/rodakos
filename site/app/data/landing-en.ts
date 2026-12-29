import { SITE_LINKS_EN } from '~/config/links'
import type { LandingCopy } from '~/types/landing'

export const LANDING_COPY_EN: LandingCopy = {
  meta: {
    title: 'RodakOS — Give your ESP32 a phone-like OS',
    description:
      'An open-source OS for BigSmart with swipeable home screens, Control Center, a voice assistant and 16 apps. Also available for ESP32, C3 and S3 boards.'
  },
  nav: {
    links: [
      { label: 'Apps', to: '/#apps-shell', hash: '#apps-shell' },
      { label: 'Voice', to: '/#voice', hash: '#voice' },
      { label: 'Supported boards', to: '/#highlights', hash: '#highlights' },
      { label: 'Open ecosystem', to: '/#hardware', hash: '#hardware' },
      { label: 'Get started', to: '/#build-flash', hash: '#build-flash' }
    ],
    docsLabel: 'Docs',
    protocolsLabel: 'Protocol Lab',
    githubCta: 'GitHub',
    searchLabel: 'Search docs',
    localeToggleLabel: '中文'
  },
  hero: {
    badge: 'Open-source firmware · ESP32-S3 · BigSmart',
    titleLine1: 'Give your ESP32',
    titleLine2: 'a phone-like OS',
    description:
      'Swipe home screens, pull down Control Center, talk to a voice assistant and run 16 apps. Flash BigSmart and it\'s ready.',
    primaryCta: 'Explore the apps',
    secondaryCta: 'GitHub',
    docsCta: 'Quick start',
    hint: 'Also available for ESP32, C3 and S3 boards',
    previewTabs: [
      {
        id: 'home',
        label: 'Home',
        icon: 'i-lucide-layout-grid',
        title: 'BigSmart home screen',
        alt: 'Simulated 320×240 render of the RodakOS Home screen showing category-gradient Ionicons tiles, top status bar, and page dots.',
        caption: 'Swipe between pages. Press and hold to organize icons.',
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
        caption: 'Captions appear at the bottom as the assistant speaks.',
        darkSrc: 'screenshots/voice-caption-dark.webp',
        lightSrc: 'screenshots/voice-caption-light.webp'
      },
      {
        id: 'calendar',
        label: 'Calendar',
        icon: 'i-lucide-calendar-days',
        title: 'Offline calendar',
        alt: 'Simulated 320×240 render of the RodakOS month calendar showing Gregorian dates paired with 12 px lunar dates in every cell.',
        caption: 'Check lunar dates, solar terms and holidays offline.',
        darkSrc: 'screenshots/calendar-dark.webp',
        lightSrc: 'screenshots/calendar-light.webp'
      },
      {
        id: 'gyro',
        label: 'Level',
        icon: 'i-lucide-compass',
        title: 'Bubble level',
        alt: 'Simulated 320×240 render of the RodakOS Gyro app with a circular bubble canvas on the left and roll, pitch, yaw readouts plus zero and freeze controls on the right.',
        caption: 'Set zero on a flat surface, then measure the angle.',
        darkSrc: 'screenshots/gyro-dark.webp',
        lightSrc: 'screenshots/gyro-light.webp'
      },
      {
        id: 'smart',
        label: 'Lights',
        icon: 'i-lucide-lightbulb',
        title: 'Onboard lights',
        alt: 'Simulated 320×240 render of the RodakOS Smart lighting overview showing multiple room lights, brightness, and toggles.',
        caption: 'Slide to adjust brightness. Tap to pick a color.',
        darkSrc: 'screenshots/smart-dark.webp',
        lightSrc: 'screenshots/smart-light.webp'
      },
      {
        id: 'themes',
        label: 'Themes',
        icon: 'i-lucide-palette',
        title: 'Themes and wallpaper',
        alt: 'Simulated 320×240 render of the RodakOS Themes app displaying built-in presets, appearance pack status, and publisher trust controls.',
        caption: 'Switch between four color themes with a tap.',
        darkSrc: 'screenshots/themes-dark.webp',
        lightSrc: 'screenshots/themes-light.webp'
      }
    ],
    showcase: {
      realRenderBadge: 'Demo',
      demoDataNote: 'Tap the screen to try it. Swipe down from the top for Control Center.',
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
    headline: 'Supported boards',
    title: 'Use the ESP32 you already have',
    description:
      'Build just the features your board needs. Start with a sensor or add a small display to see readings at a glance.',
    profiles: {
      headless: {
        title: 'Connected sensor',
        description: 'Connect a temperature and humidity sensor to send readings automatically.'
      },
      oled: {
        title: 'OLED display',
        description: 'View readings in black and white. Press the button to turn the page.'
      },
      display: {
        title: 'Color display',
        description: 'Check temperature, humidity and connection status on a 240×240 display.'
      },
      bigsmart: {
        title: 'BigSmart',
        description: 'The full phone-like experience.'
      }
    },
    board: 'Choose a sensor board or product',
    used: 'Firmware',
    free: 'Free',
    guide: 'Choose which features to build',
    evidence: 'Firmware sizes and test results',
    peripherals: 'Display wiring guide',
    warning: 'Run in PowerShell at the repo root. The script clears the target build directory. Save a copy of the root sdkconfig before switching boards. These commands only build firmware.',
    bigsmartWarning: 'Run in PowerShell at the repository root. This clears all of build/, including other targets and packages. Back up any files you need and the root sdkconfig first. This command only builds firmware.'
  },
  appsShell: {
    headline: 'BigSmart · Built-in apps',
    title: '16 apps, familiar gestures',
    description:
      'The calendar, clock and level work right away. Insert an SD card to take photos, record audio and play music.',
    access: { local: 'Offline', lan: 'Wi-Fi required', rodak: 'Rodak required' },
    features: [
      {
        icon: 'i-lucide-panels-top-left',
        title: 'Home screen',
        description: 'Press and hold to organize icons in folders across up to eight pages.'
      },
      {
        icon: 'i-lucide-hand',
        title: 'Control Center',
        description: 'Swipe down from the top to adjust brightness or lock the screen.'
      },
      {
        icon: 'i-lucide-sliders-horizontal',
        title: 'Side button',
        description: 'Press once for Control Center, twice for lights or hold to lock.'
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
    headline: 'Voice assistant',
    title: 'Just say "Ni Hao Da Ke"',
    description:
      'BigSmart recognizes the wake word locally. Interrupt at any time and follow the reply with captions.',
    diagramNote: 'Connect to Rodak for voice chat and reminders.',
    labCta: 'Try the lab',
    handbookCta: 'Protocol guide',
    stages: [
      {
        id: 'wake',
        step: '01',
        title: 'Wake',
        icon: 'i-lucide-ear',
        summary: 'Start speaking when you hear the chime.'
      },
      {
        id: 'connect',
        step: '02',
        title: 'Connect',
        icon: 'i-lucide-lock',
        summary: 'BigSmart verifies your server and sends audio over an encrypted connection.'
      },
      {
        id: 'duplex',
        step: '03',
        title: 'Interrupt',
        icon: 'i-lucide-audio-waveform',
        summary: 'Start talking to interrupt a reply.'
      },
      {
        id: 'caption',
        step: '04',
        title: 'Captions',
        icon: 'i-lucide-captions',
        summary: 'Read along at the bottom of the screen.'
      },
      {
        id: 'announce',
        step: '05',
        title: 'Reminders',
        icon: 'i-lucide-megaphone',
        summary: 'Rodak can send spoken reminders. Hardware testing is pending.'
      }
    ],
    cards: [
      {
        icon: 'i-lucide-network',
        title: 'Three channels',
        description: 'HTTPS handles pairing and downloads. MQTT carries commands. WebSocket streams audio.'
      },
      {
        icon: 'i-lucide-history',
        title: 'No duplicate actions',
        description:
          'The device remembers up to 64 recent commands and replays their results. This protection ends after a reboot or eviction.'
      },
      {
        icon: 'i-lucide-file-code-2',
        title: 'Try it in your browser',
        description: 'Inspect messages, decode audio and verify signatures without a board.'
      }
    ]
  },
  hardware: {
    headline: 'Open ecosystem',
    title: 'Explore the hardware and software',
    description: 'Download schematics, PCB projects and a printable case. Use Rodak Desktop to flash your board and set up Wi-Fi.',
    projects: [
      {
        id: 'hardware',
        badge: 'Open hardware',
        repoLabel: 'rymcu/BigSmart-Open',
        title: 'BigSmart board',
        description: 'A 2.8-inch touchscreen, two microphones, a speaker and a camera in one device.',
        icon: 'i-lucide-circuit-board',
        to: SITE_LINKS_EN.hardware,
        ctaLabel: 'Visit BigSmart-Open Repo'
      },
      {
        id: 'esp32-open',
        badge: 'Open hardware',
        repoLabel: 'rymcu/ESP32-Open',
        title: 'ESP32-Open boards',
        description: 'Three starter boards for ESP32, C3 and S3, with EasyEDA projects and pinout diagrams.',
        icon: 'i-lucide-cpu',
        to: SITE_LINKS_EN.esp32Open,
        ctaLabel: 'Visit ESP32-Open'
      },
      {
        id: 'rodak',
        badge: 'Companion app',
        repoLabel: 'rymcu/rodak-releases',
        title: 'Rodak desktop app',
        description: 'Flash over USB, set up Wi-Fi, chat by voice and view the screen remotely.',
        icon: 'i-lucide-monitor',
        to: SITE_LINKS_EN.rodakReleases,
        ctaLabel: 'Open Rodak Releases'
      }
    ],
    enclosureHeadline: 'BigSmart · 3D simulator',
    enclosureTitle: 'Try RodakOS on the model',
    enclosureDescription: 'Swipe the display, launch an app, or press a hardware key. Inspect the main board, camera, battery, and speaker at close range.',
    enclosureCta: 'Read Hardware & Enclosure Guide',
    enclosureFeatures: [
      {
        icon: 'i-lucide-monitor-smartphone',
        title: '16 built-in apps',
        description: 'The browser runs the LVGL interface from the firmware. Take a picture with the virtual camera and view it in Photos.'
      },
      {
        icon: 'i-lucide-clapperboard',
        title: 'Record the display',
        description: 'Export a 30 fps image sequence for Blender or replay your gestures on an updated build.'
      },
      {
        icon: 'i-lucide-box',
        title: 'Removable desktop stand',
        description: 'Tilt the screen by 15° for an easier view from your desk.'
      },
      {
        icon: 'i-lucide-wrench',
        title: 'Two screw sizes',
        description: 'Assemble the six printed parts with 11 M2×5 and 8 M3×6 self-tapping screws.'
      }
    ],
    partitionTitle: 'Recover from a failed update',
    partitionBadge: 'BigSmart · System updates',
    partitionSummary: 'BigSmart saves the update to the SD card and verifies it before writing. If the new version fails to start, Recovery restores the previous version.',
    partitionNote: 'Recovery needs a valid backup on the SD card. Host and device checks cover software resets. Power cut tests remain pending. The partition diagram is not to scale.',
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
    headline: 'Get started',
    title: 'Two ways to get started',
    description: 'Use Rodak with a ready-made package or build from source to customize your board.',
    quickstart: {
      badge: 'Existing package',
      title: 'Flash a package',
      description: 'Choose a firmware package in Rodak, connect over USB and click to flash.',
      icon: 'i-lucide-usb',
      highlights: [
        'Back up your data before migrating to Recovery. The first migration erases device settings.',
        'Configure Wi-Fi and server trust over USB.',
        'A connected BigSmart can also pair over the LAN with a six-digit code.'
      ],
      primaryLabel: 'Download Rodak Desktop',
      primaryTo: SITE_LINKS_EN.rodakReleases,
      primaryExternal: true,
      secondaryLabel: 'Read Getting Started',
      secondaryTo: SITE_LINKS_EN.docsStart
    },
    developer: {
      badge: 'Developer tools',
      title: 'Build it yourself',
      description: 'Install ESP-IDF 6.0.2 and build for any supported board with one command.',
      icon: 'i-lucide-terminal',
      highlights: [
        'A clean build clears its output directory.',
        'Use the BigSmart flash script to protect the Recovery partition.'
      ],
      primaryLabel: 'Read Build & Flash Guide',
      primaryTo: SITE_LINKS_EN.docsFlash,
      secondaryLabel: 'Browse Source on GitHub',
      secondaryTo: SITE_LINKS_EN.github,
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
    readinessTitle: 'Still in testing',
    readinessBadge: 'NO_GO',
    readinessDesc: 'Ready for experiments and development. Three checks remain before production.',
    readinessGates: [
      {
        issue: '#30',
        url: SITE_LINKS_EN.issueSigning,
        label: 'Production-signed update'
      },
      {
        issue: '#29',
        url: SITE_LINKS_EN.issuePowerCut,
        label: 'Power cut tests'
      },
      {
        issue: '#28',
        url: SITE_LINKS_EN.issueSoak,
        label: 'Eight hours of continuous operation'
      }
    ],
    readinessCta: 'View hardware results'
  },
  faq: {
    title: 'Frequently asked questions',
    items: [
      {
        label: 'What works offline?',
        icon: 'i-lucide-wifi-off',
        content: 'Use the calendar, clock, themes and light controls offline. Add an SD card for photos and music. Voice chat and messages need Rodak.'
      },
      {
        label: 'Can I install new apps?',
        icon: 'i-lucide-package',
        content: 'The build compiles apps into the firmware. Rebuild and flash the firmware to add an app.'
      },
      {
        label: 'Can I use RodakOS without BigSmart?',
        icon: 'i-lucide-circuit-board',
        content: 'Yes. ESP32, C3 and S3 boards can run sensor nodes and small displays.'
      },
      {
        label: 'Why does BigSmart need its own flash script?',
        icon: 'i-lucide-shield-alert',
        content: 'BigSmart reserves a partition for Recovery. The default flash command targets that partition.'
      },
      {
        label: 'Can a 4 MB board drive a screen?',
        icon: 'i-lucide-monitor',
        content: 'Yes. The color temperature and humidity display runs on a 4 MB S3 board.'
      }
    ],
    ctaTitle: 'Grab a board and try it',
    ctaDescription: 'Explore the source, read the docs or try the protocols in your browser.',
    primaryCta: 'Explore on GitHub',
    secondaryCta: 'Read Documentation',
    tertiaryCta: 'Open Protocol Lab'
  },
  footer: {
    tagline: 'An open-source ESP32 system that makes a development board feel like a phone.',
    copyright: 'Copyright © 2026 RYMCU · RodakOS',
    columns: [
      {
        label: 'Get Started',
        children: [
          { label: 'Boards and features', to: SITE_LINKS_EN.docsTrimming },
          { label: 'Introduction to RodakOS', to: SITE_LINKS_EN.docsStart },
          { label: 'Build & Safe Flashing', to: SITE_LINKS_EN.docsFlash },
          { label: 'BigSmart & 3D Enclosure', to: SITE_LINKS_EN.docsHardware }
        ]
      },
      {
        label: 'Architecture & Protocols',
        children: [
          { label: 'Layers & Boot Order', to: SITE_LINKS_EN.docsArchitecture },
          { label: 'Protocols Overview', to: SITE_LINKS_EN.docsProtocols },
          { label: 'Protocol handbook', to: SITE_LINKS_EN.docsHandbook },
          { label: 'Interactive Protocol Lab', to: SITE_LINKS_EN.protocolsLabPath }
        ]
      },
      {
        label: 'Ecosystem & Repos',
        children: [
          { label: 'RodakOS on GitHub', to: SITE_LINKS_EN.github, target: '_blank' },
          { label: 'BigSmart-Open Hardware', to: SITE_LINKS_EN.hardware, target: '_blank' },
          { label: 'Rodak Desktop & NAS', to: SITE_LINKS_EN.rodakReleases, target: '_blank' }
        ]
      }
    ]
  }
}
