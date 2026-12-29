import { SITE_LINKS } from '~/config/links'
import type { LandingCopy } from '~/types/landing'

export const LANDING_COPY_ZH: LandingCopy = {
  meta: {
    title: 'RodakOS — 让 ESP32 用起来像手机',
    description: '开源 ESP32 系统。滑动桌面、控制中心、语音助手和 16 款应用，刷进 BigSmart 开机就能用。'
  },
  nav: {
    links: [
      { label: '应用', to: '/#apps-shell', hash: '#apps-shell' },
      { label: '语音', to: '/#voice', hash: '#voice' },
      { label: '适用硬件', to: '/#highlights', hash: '#highlights' },
      { label: '开源生态', to: '/#hardware', hash: '#hardware' },
      { label: '快速上手', to: '/#build-flash', hash: '#build-flash' }
    ],
    docsLabel: '开发文档',
    protocolsLabel: '协议实验室',
    githubCta: 'GitHub',
    searchLabel: '搜索文档',
    localeToggleLabel: 'EN'
  },
  hero: {
    badge: '固件开源 · ESP32-S3 · BigSmart',
    titleLine1: '给 ESP32',
    titleLine2: '装一个像手机的系统',
    description: '滑动桌面、下拉控制中心、语音助手、16 款应用。刷进 BigSmart，开机就能用。',
    primaryCta: '看看内置应用',
    secondaryCta: 'GitHub',
    docsCta: '快速上手',
    hint: '也支持 ESP32 / C3 / S3 核心板',
    previewTabs: [
      {
        id: 'home',
        label: '桌面',
        icon: 'i-lucide-layout-grid',
        title: 'BigSmart 触控桌面',
        alt: 'RodakOS 模拟的 320×240 Home 桌面，展示 Ionicons 分类渐变圆角图标、顶部状态栏与多页指示器。',
        caption: '左右滑翻页，长按整理图标。',
        darkSrc: 'screenshots/home-dark.webp',
        lightSrc: 'screenshots/home-light.webp',
        supportsFirmwareThemes: true
      },
      {
        id: 'voice-caption',
        label: '字幕',
        icon: 'i-lucide-captions',
        title: '语音字幕',
        alt: 'RodakOS 模拟的 Home 桌面与 Shell 顶部层磨砂质感语音字幕浮层。',
        caption: '助手说话时，底部同步显示字幕。',
        darkSrc: 'screenshots/voice-caption-dark.webp',
        lightSrc: 'screenshots/voice-caption-light.webp'
      },
      {
        id: 'calendar',
        label: '日历',
        icon: 'i-lucide-calendar-days',
        title: '离线日历',
        alt: 'RodakOS 模拟的 320×240 月历界面，每个日期格内排布公历与 12px 农历/节气小字。',
        caption: '农历、节气、节日，离线可查。',
        darkSrc: 'screenshots/calendar-dark.webp',
        lightSrc: 'screenshots/calendar-light.webp'
      },
      {
        id: 'gyro',
        label: '水平仪',
        icon: 'i-lucide-compass',
        title: '气泡水平仪',
        alt: 'RodakOS 模拟的 Gyro 水平仪界面，左侧为 154×154 圆形气泡画布，右侧显示滚转、俯仰、偏航角度以及归零和定格按钮。',
        caption: '放平后归零，就能测倾角。',
        darkSrc: 'screenshots/gyro-dark.webp',
        lightSrc: 'screenshots/gyro-light.webp'
      },
      {
        id: 'smart',
        label: '灯控',
        icon: 'i-lucide-lightbulb',
        title: '板载灯光',
        alt: 'RodakOS 模拟的 Smart 智能灯控总览界面，显示多盏灯光卡片、亮度与开关状态。',
        caption: '滑动调亮度，点选换颜色。',
        darkSrc: 'screenshots/smart-dark.webp',
        lightSrc: 'screenshots/smart-light.webp'
      },
      {
        id: 'themes',
        label: '主题',
        icon: 'i-lucide-palette',
        title: '主题和壁纸',
        alt: 'RodakOS 模拟的 Themes 外观设置界面，展示主题配色、外观包状态与物理确认发布者信任入口。',
        caption: '四套配色，一键切换。',
        darkSrc: 'screenshots/themes-dark.webp',
        lightSrc: 'screenshots/themes-light.webp'
      }
    ],
    showcase: {
      realRenderBadge: '交互演示',
      demoDataNote: '点屏幕试试，顶部下滑打开控制中心。',
      themeLabel: '配色',
      themeNames: {
        dark: '深色',
        light: '浅色',
        blue: '深蓝',
        green: '森绿'
      },
      expandLabel: '全屏体验',
      zoomInLabel: '放大至 1:1',
      fitLabel: '适应窗口',
      closeLabel: '关闭',
      mobileHint: '直接点击屏幕图标或在全屏中交互体验',
      prevSlideLabel: '上一张屏幕',
      nextSlideLabel: '下一张屏幕',
      carouselHint: '点击应用图标试用。'
    }
  },
  highlights: {
    headline: '适用硬件',
    title: '手边的 ESP32 也能装',
    description: '同一套系统可以按板子精简。没有屏幕就做传感器，加一块小屏就做显示器。',
    profiles: {
      headless: {
        title: '联网温湿度计',
        description: '接上传感器，数据自动上传。'
      },
      oled: {
        title: 'OLED 小屏',
        description: '黑白小屏显示读数，按键翻页。'
      },
      display: {
        title: '彩屏温湿度计',
        description: '240×240 彩屏显示温湿度和网络状态。'
      },
      bigsmart: {
        title: 'BigSmart',
        description: '完整的手机式系统。'
      }
    },
    board: '选择无屏开发板或产品',
    used: '固件',
    free: '剩余',
    guide: '只编译用得到的功能。怎么选',
    evidence: '查看固件大小与测试记录',
    peripherals: '小屏接线指南',
    warning: '在仓库根目录用 PowerShell 运行。脚本会清理目标构建目录，切换板卡前请另存根目录 sdkconfig。命令只编译，不刷机。',
    bigsmartWarning: '在仓库根目录用 PowerShell 运行。此命令会清空整个 build/，包括其他目标和历史固件包。请先备份所需文件和根目录 sdkconfig。此步只编译，不刷机。'
  },
  appsShell: {
    headline: 'BigSmart · 内置应用',
    title: '16 款应用，像手机一样用',
    description: '日历、时钟、水平仪开机即用。插上 SD 卡，就能拍照、录音、听歌。',
    access: { local: '离线可用', lan: '需 Wi-Fi', rodak: '需 Rodak' },
    features: [
      {
        icon: 'i-lucide-panels-top-left',
        title: '桌面',
        description: '长按整理图标，可建文件夹，最多 8 页。'
      },
      {
        icon: 'i-lucide-hand',
        title: '控制中心',
        description: '从顶部下滑，调亮度或锁屏。'
      },
      {
        icon: 'i-lucide-sliders-horizontal',
        title: '侧键',
        description: '单击打开控制中心，双击打开灯控，长按锁屏。'
      }
    ],
    categories: [
      {
        id: 'system',
        label: '系统与外观',
        icon: 'i-lucide-layout-grid',
        sceneId: 'home-page2',
        screenTitle: '桌面第二页',
        screenCaption: '试着打开主题，切换桌面配色。',
        screenAlt: '桌面第二页的网络唤醒、主题和消息图标',
        darkSrc: 'screenshots/home-page2-dark.webp',
        note: '按 BOOT 回到桌面。打开锁屏或控制中心会保留当前应用。',
        apps: [
          {
            id: 'home',
            name: 'Home 桌面',
            icon: 'i-lucide-home',
            slotColor: '#5A6E8C',
            summary: '用文件夹整理图标，点未读红点打开消息。',
            access: 'local'
          },
          {
            id: 'settings',
            name: 'Settings 设置',
            icon: 'i-lucide-settings',
            slotColor: '#5A6E8C',
            summary: '配置 Wi-Fi、亮度和 USB 读卡模式。',
            access: 'local'
          },
          {
            id: 'themes',
            name: 'Themes 主题',
            icon: 'i-lucide-palette',
            slotColor: '#5A6E8C',
            summary: '切换四套配色，预览外观包并确认发布者。',
            access: 'local'
          },
          {
            id: 'system',
            name: 'System 系统信息',
            icon: 'i-lucide-info',
            slotColor: '#5A6E8C',
            summary: '查看版本、网络、内存和存储空间。',
            access: 'local'
          }
        ]
      },
      {
        id: 'voice-smart',
        label: '语音与智能',
        icon: 'i-lucide-sparkles',
        sceneId: 'assistant',
        screenTitle: '语音助手',
        screenCaption: '在这里查看唤醒开关和连接状态。退出应用后仍可唤醒助手。',
        screenAlt: '语音助手的唤醒开关和连接状态',
        darkSrc: 'screenshots/assistant-dark.webp',
        note: '板载灯可以直接调节。网络唤醒需要 Wi-Fi，语音对话和消息同步需要 Rodak。',
        apps: [
          {
            id: 'assistant',
            name: 'Assistant 语音助手',
            icon: 'i-lucide-message-circle',
            slotColor: '#23919F',
            summary: '开关本地唤醒，检查与 Rodak 的连接。',
            access: 'rodak'
          },
          {
            id: 'smart',
            name: 'Smart 智能灯控',
            icon: 'i-lucide-lightbulb',
            slotColor: '#23919F',
            summary: '调整板载灯的亮度和颜色，联网后可同步灯光状态。',
            access: 'local'
          },
          {
            id: 'messages',
            name: 'Messages 消息中心',
            icon: 'i-lucide-bell',
            slotColor: '#C23A6E',
            summary: '完成待办或推迟 10、30、60 分钟。投屏时隐藏正文。',
            access: 'rodak'
          },
          {
            id: 'wol',
            name: 'Wake 网络唤醒',
            icon: 'i-lucide-power',
            slotColor: '#C23A6E',
            summary: '保存最多 8 台电脑，通过局域网发送唤醒包。',
            access: 'lan'
          }
        ]
      },
      {
        id: 'media',
        label: '多媒体',
        icon: 'i-lucide-disc-3',
        sceneId: 'recorder',
        screenTitle: '录音机',
        screenCaption: '录音时查看电平，停止后可回放刚才的录音。',
        screenAlt: '录音计时器和电平表',
        darkSrc: 'screenshots/recorder-dark.webp',
        note: '保存照片和录音需要 FAT 格式的 microSD 卡。',
        apps: [
          {
            id: 'recorder',
            name: 'Recorder 录音机',
            icon: 'i-lucide-mic',
            slotColor: '#D0644E',
            summary: '查看输入电平、测试扬声器、录制并回放 WAV。',
            access: 'local'
          },
          {
            id: 'music',
            name: 'Music 音乐',
            icon: 'i-lucide-music',
            slotColor: '#D0644E',
            summary: '播放 /music 下的 MP3 和 16 位 PCM WAV。',
            access: 'local'
          },
          {
            id: 'camera',
            name: 'Camera 相机',
            icon: 'i-lucide-camera',
            slotColor: '#D0644E',
            summary: '用 GC0308 取景，拍照后保存到 SD 卡。',
            access: 'local'
          },
          {
            id: 'photos',
            name: 'Photos 相册',
            icon: 'i-lucide-image',
            slotColor: '#B87A22',
            summary: '浏览 /photos 和 /DCIM 中的 JPG、PNG、BMP 图片。',
            access: 'local'
          }
        ]
      },
      {
        id: 'tools',
        label: '效率工具',
        icon: 'i-lucide-wrench',
        sceneId: 'calendar',
        screenTitle: '日历',
        screenCaption: '点选日期查看当天的农历、节气和节日。',
        screenAlt: '按月显示的日历',
        darkSrc: 'screenshots/calendar-dark.webp',
        lightSrc: 'screenshots/calendar-light.webp',
        note: '本地时钟和日历可离线使用。自动校时需要连接时间服务器。',
        apps: [
          {
            id: 'calendar',
            name: 'Calendar 农历日历',
            icon: 'i-lucide-calendar',
            slotColor: '#3D7DD3',
            summary: '查询 1900 至 2100 年的农历、节气和节日。',
            access: 'local'
          },
          {
            id: 'gyro',
            name: 'Gyro 陀螺仪',
            icon: 'i-lucide-compass',
            slotColor: '#3D7DD3',
            summary: '测量倾角，支持归零和定格。',
            access: 'local'
          },
          {
            id: 'clock',
            name: 'Clock 时钟',
            icon: 'i-lucide-clock',
            slotColor: '#B87A22',
            summary: '查看本地时间，联网后可用 SNTP 校时。',
            access: 'local'
          },
          {
            id: 'files',
            name: 'Files 文件管理',
            icon: 'i-lucide-folder',
            slotColor: '#7A7068',
            summary: '浏览 SD 卡、查看大图和管理文件。',
            access: 'local'
          }
        ]
      }
    ]
  },
  voice: {
    headline: '语音助手',
    title: '喊一声“你好达克”',
    description: '唤醒词在本机识别。聊天时可以随时打断，回答带字幕。',
    diagramNote: '语音对话和提醒需要连接 Rodak。',
    labCta: '打开协议实验室',
    handbookCta: '阅读协议手册',
    stages: [
      {
        id: 'wake',
        step: '01',
        title: '唤醒',
        icon: 'i-lucide-ear',
        summary: '听到“叮”一声就开口。'
      },
      {
        id: 'connect',
        step: '02',
        title: '连接',
        icon: 'i-lucide-lock',
        summary: '先确认是你的服务器，再加密传语音。'
      },
      {
        id: 'duplex',
        step: '03',
        title: '插话',
        icon: 'i-lucide-audio-waveform',
        summary: '它说话时，你可以随时打断。'
      },
      {
        id: 'caption',
        step: '04',
        title: '字幕',
        icon: 'i-lucide-captions',
        summary: '回答时，屏幕底部同步显示文字。'
      },
      {
        id: 'announce',
        step: '05',
        title: '提醒',
        icon: 'i-lucide-megaphone',
        summary: '服务器可以主动播报语音提醒（真机待测）。'
      }
    ],
    cards: [
      {
        icon: 'i-lucide-network',
        title: '三条通道',
        description: 'HTTPS 负责配对和下载，MQTT 收发命令，WebSocket 传语音。'
      },
      {
        icon: 'i-lucide-history',
        title: '命令不重复执行',
        description: '设备会记住最近 64 条命令，同一条命令重发时不会再执行一遍。重启或记录被覆盖后除外。'
      },
      {
        icon: 'i-lucide-file-code-2',
        title: '浏览器里试协议',
        description: '不接开发板，也能查看消息、解析音频、验证签名。'
      }
    ]
  },
  hardware: {
    headline: '开源生态',
    title: '从硬件到软件，一起探索',
    description: '下载原理图、PCB 工程和 3D 外壳，用 Rodak 桌面端刷机、配网。',
    projects: [
      {
        id: 'hardware',
        badge: '开源硬件',
        repoLabel: 'rymcu/BigSmart-Open',
        title: 'BigSmart 开发板',
        description: '2.8 寸触屏、双麦克风、喇叭、摄像头，全部集成在一台设备上。',
        icon: 'i-lucide-circuit-board',
        to: SITE_LINKS.hardware,
        ctaLabel: '访问 BigSmart-Open 仓库'
      },
      {
        id: 'esp32-open',
        badge: '开源硬件',
        repoLabel: 'rymcu/ESP32-Open',
        title: 'ESP32-Open 核心板',
        description: 'ESP32、C3、S3 三款入门板，附立创 EDA 工程和引脚图。',
        icon: 'i-lucide-cpu',
        to: SITE_LINKS.esp32Open,
        ctaLabel: '访问 ESP32-Open 仓库'
      },
      {
        id: 'rodak',
        badge: '配套软件',
        repoLabel: 'rymcu/rodak-releases',
        title: 'Rodak 桌面端',
        description: '用 USB 刷机、配网，开启语音对话和远程看屏。',
        icon: 'i-lucide-monitor',
        to: SITE_LINKS.rodakReleases,
        ctaLabel: '前往 Rodak Releases'
      }
    ],
    enclosureHeadline: 'BigSmart · 3D 模拟器',
    enclosureTitle: '在模型上试用 RodakOS',
    enclosureDescription: '直接滑动屏幕、打开应用，或按下机身按键。查看内部零件时，可以单独旋转主板、摄像头、电池和喇叭。',
    enclosureCta: '查看硬件与 3D 外壳指南',
    enclosureFeatures: [
      {
        icon: 'i-lucide-monitor-smartphone',
        title: '16 个内置应用',
        description: '浏览器运行固件中的 LVGL 界面。用虚拟相机拍照，再去相册找找这张照片。'
      },
      {
        icon: 'i-lucide-clapperboard',
        title: '录制屏幕操作',
        description: '导出 30 帧每秒的屏幕序列用于 Blender，也可以用手势文件在新版界面重放。'
      },
      {
        icon: 'i-lucide-box',
        title: '可拆卸的桌面底座',
        description: '装上底座，屏幕倾斜 15°，放在桌上抬眼就能看。'
      },
      {
        icon: 'i-lucide-wrench',
        title: '两种常用螺丝',
        description: '6 个打印件用 11 颗 M2×5 和 8 颗 M3×6 自攻螺丝装配。'
      }
    ],
    partitionTitle: '升级失败也能恢复',
    partitionBadge: 'BigSmart · 系统更新',
    partitionSummary: '升级包先存到 SD 卡，校验通过后才写入。新版本起不来时，自动恢复旧版本。',
    partitionNote: '恢复需要 SD 卡上有可用的备份。已测试软件重启，断电测试尚未完成。分区示意图未按比例绘制。',
    partitions: [
      {
        name: 'sys',
        subType: 'nvs / otadata / phy_init / ota_state',
        offset: '0x9000',
        sizeLabel: '60 KiB',
        widthPercent: 8,
        colorClass: 'bg-slate-600',
        role: '保存系统设置、启动分区选择、射频参数和升级记录。'
      },
      {
        name: 'recovery',
        subType: 'app / factory',
        offset: '0x20000',
        sizeLabel: '2.5 MiB',
        widthPercent: 20,
        colorClass: 'bg-amber-600',
        role: '独立恢复程序，负责核验并写入主应用。'
      },
      {
        name: 'app (ota_0)',
        subType: 'app / ota_0',
        offset: '0x2a0000',
        sizeLabel: '13.3125 MiB',
        widthPercent: 66,
        colorClass: 'bg-sky-600',
        role: '容纳桌面、16 款应用、字库和本地唤醒模型。'
      },
      {
        name: 'core',
        subType: 'data / coredump',
        offset: '0xff0000',
        sizeLabel: '64 KiB',
        widthPercent: 6,
        colorClass: 'bg-rose-600',
        role: '记录异常退出时的调试信息。'
      }
    ],
    enclosureImageCaption:
      '来自 BigSmart-Open/enclosure/v6_parametric 的参数化装配爆炸图与 15° 桌面底座视角（build123d 自动做干涉检查）。',
    enclosureImageAlt: 'RodakOS build123d 全参数化 3D 打印外壳爆炸装配图与 15 度桌面底座渲染图。'
  },
  buildFlash: {
    headline: '快速上手',
    title: '两种上手方式',
    description: '有固件包就用 Rodak。想改功能或换一块板子，可以从源码编译。',
    quickstart: {
      badge: '已有固件包',
      title: '直接刷机',
      description: '在 Rodak 里选好固件包，插上 USB 一键刷入。',
      icon: 'i-lucide-usb',
      highlights: [
        '首次迁移到恢复分区会清空设备数据，请先备份。',
        '通过 USB 配置 Wi-Fi 和可信服务端。',
        '已联网的 BigSmart 也可用屏幕上的六位码首次连接 Rodak。'
      ],
      primaryLabel: '获取 Rodak 桌面端',
      primaryTo: SITE_LINKS.rodakReleases,
      primaryExternal: true,
      secondaryLabel: '首次连接指南',
      secondaryTo: SITE_LINKS.docsStart
    },
    developer: {
      badge: '开发环境',
      title: '自己编译',
      description: '装好 ESP-IDF 6.0.2，一条命令编译任意板子。',
      icon: 'i-lucide-terminal',
      highlights: [
        '构建脚本会清理所选输出目录。',
        'BigSmart 请用专用刷机脚本，避免写错恢复分区。'
      ],
      primaryLabel: '构建和刷机指南',
      primaryTo: SITE_LINKS.docsFlash,
      secondaryLabel: '查看源码',
      secondaryTo: SITE_LINKS.github,
      secondaryExternal: true
    },
    commandTabs: {
      firmwareLabel: '固件构建',
      hostTestsLabel: '主机测试',
      firmwareTitle: 'PowerShell · BigSmart',
      hostTestsTitle: 'WSL / Linux · app_model',
      firmwareCode: `. .\\activate_idf.ps1 -Version v6.0.2
.\\build_rodakos.ps1`,
      hostTestsCode: `cmake -S tests/app_model -B ~/.cache/rodakos-app-model -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build ~/.cache/rodakos-app-model
ctest --test-dir ~/.cache/rodakos-app-model --output-on-failure`,
      firmwareNote: '默认构建会清理整个 build/，包括其他目标的子目录。切换板卡前请备份 sdkconfig。签名、打包和刷机请按指南分步操作。',
      hostTestsNote: '这组命令只运行应用模型测试。完整回归还需要 ESP-IDF 6.0.2 源码，详见构建指南。'
    },
    copyLabel: '复制命令',
    copiedLabel: '已复制',
    readinessTitle: '仍在测试',
    readinessBadge: 'NO_GO',
    readinessDesc: '适合开发和尝鲜，暂不建议量产。还差三项验证：',
    readinessGates: [
      {
        issue: '#30',
        url: SITE_LINKS.issueSigning,
        label: '正式签名升级'
      },
      {
        issue: '#29',
        url: SITE_LINKS.issuePowerCut,
        label: '断电测试'
      },
      {
        issue: '#28',
        url: SITE_LINKS.issueSoak,
        label: '连续运行 8 小时'
      }
    ],
    readinessCta: '查看历次真机记录'
  },
  faq: {
    title: '常见问题',
    items: [
      {
        label: '不联网能用吗？',
        icon: 'i-lucide-wifi-off',
        content: '日历、时钟、主题、灯控离线可用，插 SD 卡还能拍照、听歌。语音和消息需要 Rodak。'
      },
      {
        label: '能装新应用吗？',
        icon: 'i-lucide-package',
        content: '不能在线安装。应用随固件一起编译，加应用需要重新刷机。'
      },
      {
        label: '没有 BigSmart 能用吗？',
        icon: 'i-lucide-circuit-board',
        content: '可以。ESP32、C3、S3 核心板能做传感器和小屏设备。'
      },
      {
        label: '为什么 BigSmart 要用专用刷机脚本？',
        icon: 'i-lucide-shield-alert',
        content: '它保留了一个恢复分区，普通刷机命令会写错位置。'
      },
      {
        label: '4 MB 的小板能带屏吗？',
        icon: 'i-lucide-monitor',
        content: '能。彩屏温湿度计示例就跑在 4 MB 的 S3 核心板上。'
      }
    ],
    ctaTitle: '拿起开发板，试试看',
    ctaDescription: '看源码、读文档，或在浏览器里试协议。',
    primaryCta: '访问 GitHub 仓库',
    secondaryCta: '阅读开发文档',
    tertiaryCta: '打开协议实验室'
  },
  footer: {
    tagline: '开源 ESP32 系统，让开发板用起来像手机。',
    copyright: 'Copyright © 2026 RYMCU · RodakOS',
    columns: [
      {
        label: '快速上手',
        children: [
          { label: '选板与功能裁剪', to: SITE_LINKS.docsTrimming },
          { label: '认识 RodakOS', to: SITE_LINKS.docsStart },
          { label: '源码构建与安全刷机', to: SITE_LINKS.docsFlash },
          { label: 'BigSmart 硬件与 3D 外壳', to: SITE_LINKS.docsHardware }
        ]
      },
      {
        label: '架构与开放协议',
        children: [
          { label: '三层架构与启动顺序', to: SITE_LINKS.docsArchitecture },
          { label: '协议体系总览', to: SITE_LINKS.docsProtocols },
          { label: '协议开发手册', to: SITE_LINKS.docsHandbook },
          { label: '协议交互实验室', to: SITE_LINKS.protocolsLabPath }
        ]
      },
      {
        label: '生态与源码仓库',
        children: [
          { label: 'RodakOS GitHub 源码', to: SITE_LINKS.github, target: '_blank' },
          { label: 'BigSmart-Open 开源硬件', to: SITE_LINKS.hardware, target: '_blank' },
          { label: 'Rodak 桌面与 NAS 工作台', to: SITE_LINKS.rodakReleases, target: '_blank' }
        ]
      }
    ]
  }
}
