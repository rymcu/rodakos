import { SITE_LINKS } from '~/config/links'
import type { LandingCopy } from '~/types/landing'

export const LANDING_COPY_ZH: LandingCopy = {
  meta: {
    title: 'RodakOS — 可按需裁剪的 ESP32 开源固件',
    description:
      '用同一套源码构建 ESP32、ESP32-C3 和 ESP32-S3 固件。从 4 MiB 无屏传感器、温湿度小屏到带语音和相机的 BigSmart，按设备选择功能，比较镜像大小，复制构建命令。'
  },
  nav: {
    links: [
      { label: '功能裁剪', to: '/#highlights', hash: '#highlights' },
      { label: '应用', to: '/#apps-shell', hash: '#apps-shell' },
      { label: '语音', to: '/#voice', hash: '#voice' },
      { label: '硬件', to: '/#hardware', hash: '#hardware' },
      { label: '构建', to: '/#build-flash', hash: '#build-flash' }
    ],
    docsLabel: '开发文档',
    protocolsLabel: '协议实验室',
    githubCta: 'GitHub',
    searchLabel: '搜索文档',
    localeToggleLabel: 'EN'
  },
  hero: {
    badge: 'ESP32 · ESP32-C3 · ESP32-S3',
    titleLine1: '一套 ESP32 固件',
    titleLine2: '按设备裁剪功能',
    description: '用 RodakOS 做一个无屏节点，给温湿度计加一块小屏，或在 BigSmart 上运行触控桌面、语音助手和相机。选好板卡，只编译需要的模块。',
    primaryCta: '对比固件配置',
    secondaryCta: '查看源码',
    docsCta: '快速上手',
    hint: '开源固件 · ESP-IDF 6.0.2 · 4 款开发板 · 3 个示例产品',
    previewTabs: [
      {
        id: 'home',
        label: '桌面',
        icon: 'i-lucide-layout-grid',
        title: 'BigSmart 触控桌面',
        alt: 'RodakOS 模拟的 320×240 Home 桌面，展示 Ionicons 分类渐变圆角图标、顶部状态栏与多页指示器。',
        caption: '左右滑动翻页，点图标打开应用。按 BOOT 返回桌面。',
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
        caption: '回复播放时，屏幕底部会显示字幕。共享屏幕时字幕自动隐藏。',
        darkSrc: 'screenshots/voice-caption-dark.webp',
        lightSrc: 'screenshots/voice-caption-light.webp'
      },
      {
        id: 'calendar',
        label: '日历',
        icon: 'i-lucide-calendar-days',
        title: '离线日历',
        alt: 'RodakOS 模拟的 320×240 月历界面，每个日期格内排布公历与 12px 农历/节气小字。',
        caption: '左右滑动切换月份，点日期查看农历、节气和节日。',
        darkSrc: 'screenshots/calendar-dark.webp',
        lightSrc: 'screenshots/calendar-light.webp'
      },
      {
        id: 'gyro',
        label: '水平仪',
        icon: 'i-lucide-compass',
        title: '气泡水平仪',
        alt: 'RodakOS 模拟的 Gyro 水平仪界面，左侧为 154×154 圆形气泡画布，右侧显示滚转、俯仰、偏航角度以及归零和定格按钮。',
        caption: '放平设备后点“归零”，再测量相对倾角。点“定格”保留读数。',
        darkSrc: 'screenshots/gyro-dark.webp',
        lightSrc: 'screenshots/gyro-light.webp'
      },
      {
        id: 'smart',
        label: '灯控',
        icon: 'i-lucide-lightbulb',
        title: '板载灯光',
        alt: 'RodakOS 模拟的 Smart 智能灯控总览界面，显示多盏灯光卡片、亮度与开关状态。',
        caption: '拖动滑块调亮度。关灯时也能预选下次亮灯的颜色。',
        darkSrc: 'screenshots/smart-dark.webp',
        lightSrc: 'screenshots/smart-light.webp'
      },
      {
        id: 'themes',
        label: '主题',
        icon: 'i-lucide-palette',
        title: '主题和壁纸',
        alt: 'RodakOS 模拟的 Themes 外观设置界面，展示主题配色、外观包状态与物理确认发布者信任入口。',
        caption: '试试四套内置配色。安装外观包前，需在设备上确认发布者。',
        darkSrc: 'screenshots/themes-dark.webp',
        lightSrc: 'screenshots/themes-light.webp'
      }
    ],
    showcase: {
      realRenderBadge: '交互演示',
      demoDataNote: '这是 BigSmart 的网页模拟。可以试用触摸和按键，读数为示例数据。',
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
    headline: '编译时裁剪',
    title: '从无屏传感器到触控终端',
    description: '同样是显示温湿度，单色 OLED 可以用 1 KiB 缓冲区直接绘制，ST7789 彩屏则用 LVGL 排版。选择配置，比较固件大小和升级空间。',
    profiles: {
      headless: {
        title: '无屏传感器',
        description: '用 AHT20 或 SHT3x 采集温湿度，通过 MQTT 上报。固件省去 LVGL、语音识别、相机和 WebRTC。'
      },
      oled: {
        title: 'OLED 按键节点',
        description: '用 1 KiB 缓冲区驱动 128×64 的 SSD1306 单色屏，无需 LVGL。按键翻页、切换温度单位或清零计数。'
      },
      display: {
        title: '温湿度彩屏',
        description: '在 240×240 的 ST7789 上显示温湿度和联网状态。保留 LVGL，去掉桌面、主题包、运动传感器和中文字库，无需 PSRAM。'
      },
      bigsmart: {
        title: 'BigSmart 触控终端',
        description: '320×240 触控桌面内置 16 款应用，支持本地唤醒、拍照和远程投屏。升级包暂存到 SD 卡，主程序独享一个大分区。'
      }
    },
    board: '选择无屏开发板或产品',
    used: '主程序',
    free: '单个应用分区剩余',
    stageA: '在 board.json 或 product.json 的 features 中选模块。单色屏示例只选 iot_kit，彩屏示例再加 ui。两者都能省去桌面、语音和相机。',
    stageB: '再用 Kconfig 选择驱动和字库。只接 AHT20 时，可以关闭 SHT3x 驱动。如果声明了温湿度功能却关闭两种驱动，构建会在配置时停止。',
    guide: '查看 12 项可选特性和依赖',
    evidence: '查看 7 个目标的构建记录 · 真机验收待完成',
    peripherals: '查看外设接线和按键示例',
    warning: '在仓库根目录用 PowerShell 运行。脚本会清理目标构建目录，切换板卡前请另存根目录 sdkconfig。命令只编译，不刷机。',
    bigsmartWarning: '在仓库根目录用 PowerShell 运行。此命令会清空整个 build/，包括其他目标和历史固件包。请先备份所需文件和根目录 sdkconfig。此步只编译，不刷机。'
  },
  appsShell: {
    headline: 'BigSmart · 触控桌面',
    title: '16 款应用，按场景试用',
    description: '不联网也能看日历、拍照、录音或听歌。连接 Rodak 后，可以语音对话、查看通知和处理待办。',
    access: { local: '本地可用', lan: '需局域网', rodak: '需 Rodak' },
    features: [
      {
        icon: 'i-lucide-panels-top-left',
        title: '长按图标整理桌面',
        description: '最多可建 8 页桌面。只加载当前页和相邻页的控件，其他应用可在“全部应用”中找到。'
      },
      {
        icon: 'i-lucide-hand',
        title: '下滑打开控制中心',
        description: '从屏幕顶部下滑就能调亮度或锁屏。关掉控制中心，继续使用刚才的应用。'
      },
      {
        icon: 'i-lucide-sliders-horizontal',
        title: '自定义 IO10 侧键',
        description: '默认单击打开控制中心，双击进入灯控，长按锁屏。可在设置中更改。'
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
    headline: 'BigSmart · 语音和协议',
    title: '一句“你好达克”之后，设备做了什么？',
    description: 'BigSmart 在本机识别唤醒词。对话时，Rodak 通过加密连接接收音频、生成回复并发回语音和字幕。',
    diagramBadge: '实时语音 v1',
    diagramNote: '主动播报由 Rodak 单独发起。设备待机时不保持语音连接。',
    labCta: '打开协议实验室',
    handbookCta: '阅读协议手册',
    stages: [
      {
        id: 'wake',
        step: '01',
        title: '本地唤醒',
        engine: 'ESP-SR MultiNet',
        metric: '本机识别',
        icon: 'i-lucide-ear',
        summary: '启用语音唤醒后，设备在本地识别“你好达克”。听到提示音就可以说话。',
        highlights: [
          '本地回声消除和自动增益帮助识别唤醒词。',
          '在语音助手中查看唤醒状态和连接提示。'
        ]
      },
      {
        id: 'connect',
        step: '02',
        title: '连接 Rodak',
        engine: 'WSS',
        metric: '验证服务端',
        icon: 'i-lucide-lock',
        summary: '设备检查访问令牌，确认服务端身份后开启语音会话。',
        highlights: [
          '令牌过期时，先向已绑定的服务端申请续期。',
          '远程相机正在推流时，设备先停止推流。'
        ]
      },
      {
        id: 'duplex',
        step: '03',
        title: '插话',
        engine: 'RAV1',
        metric: '独立播放任务',
        icon: 'i-lucide-audio-waveform',
        summary: '播放回复时，麦克风仍能采集声音。想换个问题，可以直接开口打断。',
        highlights: [
          '播放和收发分开运行，扬声器写入不会阻塞上传。',
          '同一会话可以连续追问，说“再见”即可结束。'
        ]
      },
      {
        id: 'caption',
        step: '04',
        title: '回复字幕',
        engine: 'output.caption',
        metric: '跟随播放进度',
        icon: 'i-lucide-captions',
        summary: '屏幕底部先显示处理进度，再按写入的音频帧切换字幕。',
        highlights: [
          '无需切换到语音助手应用。',
          '锁屏、打开软键盘或共享屏幕时隐藏字幕。'
        ]
      },
      {
        id: 'announce',
        step: '05',
        title: '主动播报',
        engine: 'MQTT · voice.announce',
        metric: '已通过主机测试',
        icon: 'i-lucide-megaphone',
        summary: 'Rodak 可单独发起一段播报。设备收到请求后先回复是否接收，实际播放情况还需真机验证。',
        highlights: [
          '只播放音频，不打开麦克风，也不等待追问。',
          '助手忙时只保留最新请求，30 秒内未开始处理就丢弃。'
        ]
      }
    ],
    cards: [
      {
        icon: 'i-lucide-network',
        title: '三种协议各管一件事',
        description: 'HTTPS 用于配对、续期和下载。MQTTS 传递状态和命令。WSS 传输实时音频。'
      },
      {
        icon: 'i-lucide-history',
        title: '重复命令如何处理',
        description: '同一服务端身份下，设备最多记住最近 64 条命令的结果。重启或记录被覆盖后，旧命令可能再次执行。'
      },
      {
        icon: 'i-lucide-file-code-2',
        title: '用浏览器测试协议',
        description: '查看消息示例，拆解 RAV1 音频帧，或验证 OTA 签名。无需连接开发板。'
      }
    ]
  },
  hardware: {
    headline: 'BigSmart · 硬件与配套软件',
    title: '从电路板到桌面终端',
    description: '查看硬件设计，打印外壳，再把设备连接到自己的电脑或 NAS。',
    projects: [
      {
        id: 'hardware',
        badge: '开源硬件',
        repoLabel: 'rymcu/BigSmart-Open',
        title: 'BigSmart-Open 开发板',
        description: 'ESP32-S3 搭配触控屏、双麦克风、扬声器和相机。板上还集成了六轴传感器和 RGB 灯。',
        icon: 'i-lucide-circuit-board',
        to: SITE_LINKS.hardware,
        specs: [
          'ESP32-S3 · 16 MiB Flash / 8 MiB PSRAM',
          '320×240 ST7789 + GT911 触控',
          'ES8311 + ES7210 双麦与扬声器',
          'GC0308 DVP + QMI8658 + SDMMC'
        ],
        ctaLabel: '访问 BigSmart-Open 仓库'
      },
      {
        id: 'rodak',
        badge: '配套软件',
        repoLabel: 'rymcu/rodak-releases',
        title: 'Rodak 桌面端与 NAS 服务',
        description: '通过 USB 给 BigSmart 刷机和配网。连接 Rodak 服务后，可以使用语音对话、外观工坊和远程投屏。',
        icon: 'i-lucide-monitor',
        to: SITE_LINKS.rodakReleases,
        specs: [
          'Windows 桌面 + NAS Docker',
          'USB 可信配网与可视化烧录',
          '320×240 外观工坊与签名下发',
          'WebRTC 屏幕同传与远程触控'
        ],
        ctaLabel: '前往 Rodak Releases'
      }
    ],
    enclosureHeadline: 'BigSmart · 外壳与存储',
    enclosureTitle: '打印外壳，了解内部布局',
    enclosureDescription: '转动下方的 3D 模型查看装配方式。硬件仓库提供参数化源码、STL 和 STEP 文件。',
    enclosureCta: '查看硬件与 3D 外壳指南',
    enclosureFeatures: [
      {
        icon: 'i-lucide-box',
        title: '6 个打印件和 15° 底座',
        description: '机身尺寸为 106 × 86 × 33.2 mm。外壳为两个麦克风和扬声器分别留出声道。'
      },
      {
        icon: 'i-lucide-wrench',
        title: '两种螺丝即可组装',
        description: '整机使用 19 颗 M2 和 M3 自攻螺丝。可以在 params.py 中修改尺寸，再导出模型。'
      },
      {
        icon: 'i-lucide-hard-drive',
        title: '适配其他板卡',
        description: '板卡定义集中在 rodakos_hal_boards。给现有板卡外接屏幕，可在产品目录中用 board_amend.yaml 补充接线。'
      }
    ],
    partitionTitle: 'BigSmart 的 Flash 分区示意',
    partitionBadge: '16 MiB · SD 暂存',
    partitionSummary: '升级包先存到 SD 卡，验证通过后由 Recovery 写入主分区。图中小分区已放大，实际容量以标注为准。',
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
    headline: '构建与刷机',
    title: '从哪里开始？',
    description: '已有 BigSmart 固件包，可以用 Rodak 刷机。要改功能或编译其他板卡，请用 ESP-IDF 6.0.2。',
    quickstart: {
      badge: '已有固件包',
      title: '给 BigSmart 刷机和配网',
      description: '在 Rodak 桌面端选择串口和对应的固件包。首次迁移到 Recovery 布局会清空设备数据，请先备份。',
      icon: 'i-lucide-usb',
      highlights: [
        '首次迁移使用合并镜像，日常 OTA 只上传主应用。',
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
      title: '从源码构建',
      description: '在仓库根目录运行命令。BigSmart 使用独立 Recovery，切勿在根目录运行 idf.py flash 或 idf.py app-flash。',
      icon: 'i-lucide-terminal',
      highlights: [
        '构建脚本会清理所选输出目录。',
        '4 MiB 目标使用 Direct A/B 双分区。'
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
    readinessTitle: '发布前还需要完成的验证',
    readinessBadge: '暂未达到量产要求 · NO_GO',
    readinessDesc: 'V2.1 已通过主机测试和固件构建。各板卡的真机验证仍在进行，过去的 BigSmart 记录只适用于当时测试的固件包。',
    readinessGates: [
      {
        issue: '#30',
        url: SITE_LINKS.issueSigning,
        label: '部署生产签名密钥并完成一次正式签名的 OTA 升级'
      },
      {
        issue: '#29',
        url: SITE_LINKS.issuePowerCut,
        label: '在下载、写卡和写入 Flash 或 NVS 时进行真实断电测试'
      },
      {
        issue: '#28',
        url: SITE_LINKS.issueSoak,
        label: '用正式配置连续运行 8 小时，检查内存余量'
      }
    ],
    readinessCta: '查看历次真机记录'
  },
  faq: {
    headline: '常见问题',
    title: '选板、裁剪和升级',
    description: '先看硬件和联网需求，再决定要编译哪些功能。',
    items: [
      {
        label: 'BigSmart 不联网能用哪些功能？',
        icon: 'i-lucide-wifi-off',
        content: '可以查看日历、设置主题和调节板载灯。插入 FAT 格式的 SD 卡后还可以拍照、录音和听歌。唤醒电脑需要局域网，语音对话、消息同步和远程投屏需要连接 Rodak。'
      },
      {
        label: '4 MiB Flash 能做带屏设备吗？',
        icon: 'i-lucide-clipboard-check',
        content:
          '可以参考 env_display_node。它用 ESP32-S3 驱动 240×240 的 ST7789，显示温湿度。编译时只选 iot_kit 和 ui，关闭中文字库，保留两个 OTA 分区。24 小时真机测试尚未完成。'
      },
      {
        label: 'BigSmart 为什么要用专用刷机脚本？',
        icon: 'i-lucide-shield-alert',
        content:
          'BigSmart 的 factory 分区只有 2.5 MiB，专供 Recovery 使用。日常刷新时，flash_and_test.ps1 会先核对分区表和 Recovery，再写入 otadata 和 ota_0。'
      },
      {
        label: '能从 SD 卡安装应用吗？',
        icon: 'i-lucide-package-x',
        content: '不能。应用在编译时选定并链接到固件中。添加应用后需要重新构建固件。SD 卡可存放媒体、外观包和升级文件。'
      },
      {
        label: '支持哪些开发板？',
        icon: 'i-lucide-circuit-board',
        content:
          '仓库提供 BigSmart、ESP32-DevKitC、ESP32-C3-DevKitM-1 和 ESP32-S3-DevKitC-1 四款板卡配置。先选手中的开发板，再按屏幕接口、接线和 PSRAM 规格选择产品。'
      }
    ],
    ctaTitle: '从一块开发板开始',
    ctaDescription: '查看配置示例，或在浏览器中试用设备与 Rodak 的通信协议。',
    primaryCta: '访问 GitHub 仓库',
    secondaryCta: '阅读开发文档',
    tertiaryCta: '打开协议实验室'
  },
  footer: {
    tagline: '可按需裁剪的 ESP32 开源固件，适用于无屏传感器、小屏设备和 BigSmart 触控终端。',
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
