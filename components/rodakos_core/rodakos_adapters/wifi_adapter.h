#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <functional>

/**
 * WiFi 扫描结果
 */
struct WiFiScanResult {
    std::string ssid;          // WiFi 名称
    int8_t rssi;               // 信号强度 (dBm)
    uint8_t auth_mode;         // 加密模式
    bool is_secured;           // 是否加密
};

// Live details of the current association, read from the driver on request.
struct WiFiLinkInfo {
    bool valid = false;
    int8_t rssi = 0;
    std::string gateway;
    std::string netmask;
};

/**
 * WiFi 连接状态
 */
enum class WiFiStatus {
    kDisconnected,    // 未连接
    kConnecting,      // 首次连接或已验证配置的后台恢复中
    kConnected,       // 已连接
    kFailed,          // 连接失败
};

/**
 * WiFi 适配器接口
 *
 * 提供 WiFi 扫描、连接、断开等功能
 */
class WiFiAdapter {
public:
    virtual ~WiFiAdapter() = default;

    /**
     * 初始化 WiFi
     * @return true 成功，false 失败
     */
    virtual bool Init() = 0;

    /**
     * 反初始化 WiFi
     */
    virtual void Deinit() = 0;

    /**
     * 开始扫描 WiFi
     * @param callback 扫描完成回调，传入扫描结果列表
     * @return true 扫描启动成功，false 失败
     */
    virtual bool StartScan(std::function<void(const std::vector<WiFiScanResult>&)> callback) = 0;

    /**
     * 连接到 WiFi
     * @param ssid WiFi 名称
     * @param password 密码（如果没有密码传空字符串）
     * @param callback 连接结果回调；已成功的同一配置自动恢复 IP 后会再次通知 kConnected
     * @return true 连接启动成功，false 失败
     */
    virtual bool Connect(const std::string& ssid,
                        const std::string& password,
                        std::function<void(WiFiStatus)> callback) = 0;

    /**
     * 断开 WiFi 连接
     */
    virtual void Disconnect() = 0;

    /**
     * 断开并等待驱动确认旧连接已结束。
     * @param timeout_ms 最长等待时间；0 表示只发起断开而不等待
     * @return true 已确认断开（或本来就是断开状态），false 表示仍在等待、超时或驱动拒绝
     */
    virtual bool DisconnectAndWait(uint32_t timeout_ms) = 0;

    /**
     * 获取当前连接状态
     */
    virtual WiFiStatus GetStatus() const = 0;

    /**
     * 获取当前连接的 SSID
     */
    virtual std::string GetConnectedSSID() const = 0;

    /**
     * 获取 IP 地址
     */
    virtual std::string GetIPAddress() const = 0;

    /**
     * 读取当前连接的信号强度、网关和子网掩码；未连接时 valid=false
     */
    virtual WiFiLinkInfo GetLinkInfo() const = 0;

    /**
     * 最近一次连接失败是否因为密码被拒绝（路由器改密等）；新的连接请求会清除
     */
    virtual bool LastFailureWasAuthRejected() const = 0;

    /**
     * 密码被拒的网络名；没有密码被拒时为空。界面只应对这个网络显示「密码错误」
     */
    virtual std::string AuthRejectedSSID() const = 0;

    /**
     * 声明试用期晋升是否需要云端可达确认（已绑定设备返回 true，未绑定设备返回 false）
     */
    virtual void SetTrialRequiresCloudCheck(std::function<bool()> probe) { (void)probe; }

    /**
     * 通知 WiFi 适配器当前连接已确认可达受信任云端（如 MQTT 建连成功）
     */
    virtual uint32_t CloudLinkGeneration() const { return 0; }
    virtual void NotifyCloudReachable(uint32_t generation) { (void)generation; }

    virtual void SetRollbackIPCallback(std::function<void()> callback) { (void)callback; }

    /**
     * 当凭据在连接建立之后写入存储时（如设置页配网），同步激活试用期状态机
     */
    virtual void SyncTrialFromStorage(const std::string& password) { (void)password; }

    /**
     * 注册试用期自动回滚通知回调，参数为 (失败网络 SSID, 恢复后的备份网络 SSID)
     */
    virtual void SetTrialRollbackCallback(
        std::function<void(const std::string&, const std::string&)> callback) {
        (void)callback;
    }
};

/**
 * 工厂函数：创建 WiFi 适配器实例
 */
WiFiAdapter* CreateWiFiAdapter();
