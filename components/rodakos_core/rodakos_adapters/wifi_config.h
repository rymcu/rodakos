#pragma once

#include <cstdint>
#include <string>

struct WiFiTrialState {
    bool active = false;
    bool has_backup = false;
    int32_t failed_attempts = 0;
    std::string active_ssid;
    std::string backup_ssid;
};

/**
 * WiFi 配置管理
 *
 * 保存和加载 WiFi 凭据（SSID 和密码），并在已存在确认网络时支持改配试用槽与回滚备份槽。
 */
class WiFiConfig {
public:
    WiFiConfig();
    ~WiFiConfig();

    /**
     * 保存 WiFi 凭据；若已存在已确认旧网络且凭据发生变化，则保留旧网络至备份槽并进入试用态
     */
    bool SaveCredentials(const std::string& ssid, const std::string& password);

    /**
     * 加载当前生效 WiFi 凭据
     */
    bool LoadCredentials(std::string& ssid, std::string& password);

    /**
     * 获取当前保存的 SSID
     */
    std::string GetSavedSSID();

    /**
     * 读取试用态与备份槽元信息（不返回密码）
     */
    bool GetTrialState(WiFiTrialState& state);

    /**
     * 读取试用期备份槽凭据；仅当处于试用态且备份槽非空时返回 true
     */
    bool LoadBackupCredentials(std::string& ssid, std::string& password);

    /**
     * 递增并持久化试用期跨重启尝试计数
     */
    bool RecordTrialAttempt(int32_t& out_attempts);

    /**
     * 晋升当前试用网络为已确认凭据，并清空备份槽与试用计数；
     * 若提供 expected_ssid，则仅当当前试用槽 SSID 匹配时才执行晋升。
     */
    bool ConfirmTrial(const std::string& expected_ssid = {});

    /**
     * 回滚至备份槽中的已确认网络，清空试用标记与备份槽，并返回恢复后的凭据；
     * 若提供 expected_ssid，则仅当当前试用槽 SSID 匹配时才执行回滚。
     */
    bool RollbackTrial(std::string& restored_ssid,
                       std::string& restored_password,
                       const std::string& expected_ssid = {});

    /**
     * 彻底清除当前槽、备份槽及全部试用元数据
     */
    bool ClearCredentials();

private:
    static constexpr const char* kNamespace = "wifi";
    static constexpr const char* kSSIDKey = "ssid";
    static constexpr const char* kPasswordKey = "password";
    static constexpr const char* kConfirmedKey = "confirmed";
    static constexpr const char* kTrialKey = "trial";
    static constexpr const char* kPrevSSIDKey = "prev_ssid";
    static constexpr const char* kPrevPasswordKey = "prev_pass";
    static constexpr const char* kTrialFailsKey = "trial_fails";
};
