#pragma once

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <cstdint>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>

#define ESP_CODEC_DEV_MAKE_CHANNEL_MASK(channel) (static_cast<uint16_t>(1U << (channel)))

using esp_codec_dev_handle_t = void*;
constexpr int ESP_CODEC_DEV_OK = 0;
struct esp_codec_dev_sample_info_t {
    uint8_t bits_per_sample;
    uint8_t channel;
    uint16_t channel_mask;
    uint32_t sample_rate;
    uint16_t mclk_multiple;
};

namespace fake_codec {
inline bool fail_volume_write = false;
inline int fail_open_count = 0;
inline int fail_volume_write_count = 0;
inline bool fail_in_gain_write = false;
inline bool fail_in_channel_gain_write = false;
inline uint16_t fail_in_channel_gain_mask = 0;
inline uint8_t adc_max_channel = 4;
inline std::vector<int16_t> read_samples;
inline uint32_t required_sample_rate = 0;
inline std::atomic<bool> open{false};
inline int volume = -1;
inline int volume_writes = 0;
inline int in_gain_writes = 0;
inline float last_in_gain_db = -1.0f;
inline std::vector<std::pair<uint16_t, float>> in_channel_gain_writes;
inline int opens = 0;
inline int closes = 0;
inline int initializations = 0;
inline int deinitializations = 0;
inline int handle = 0;
inline esp_codec_dev_sample_info_t format{};
inline std::mutex written_mutex;
inline std::vector<int16_t> written;

namespace detail {
inline std::mutex on_write_mutex;
inline std::condition_variable on_write_cv;
inline int on_write_active = 0;
inline std::function<void()> on_write;
}  // namespace detail

// Installs or clears the pre-write hook and drains any active invocation before returning.
// Call outside the hook itself (after releasing any gate held by an active hook).
inline void SetOnWrite(std::function<void()> callback) {
    std::function<void()> previous;
    {
        std::unique_lock<std::mutex> lock(detail::on_write_mutex);
        previous = std::move(detail::on_write);
        detail::on_write = std::move(callback);
        detail::on_write_cv.wait(lock, [] { return detail::on_write_active == 0; });
    }
}

inline void InvokeOnWrite() {
    std::function<void()> callback;
    {
        std::lock_guard<std::mutex> lock(detail::on_write_mutex);
        callback = detail::on_write;
        if (!callback) return;
        ++detail::on_write_active;
    }
    struct ActiveGuard {
        std::function<void()> fn;
        ~ActiveGuard() {
            fn = {};
            std::lock_guard<std::mutex> lock(detail::on_write_mutex);
            if (--detail::on_write_active == 0) {
                detail::on_write_cv.notify_all();
            }
        }
    } guard{std::move(callback)};
    guard.fn();
}

inline void Reset() {
    SetOnWrite({});
    fail_volume_write = false;
    fail_open_count = 0;
    fail_volume_write_count = 0;
    fail_in_gain_write = false;
    fail_in_channel_gain_write = false;
    fail_in_channel_gain_mask = 0;
    adc_max_channel = 4;
    read_samples.clear();
    required_sample_rate = 0;
    open.store(false);
    volume = -1;
    volume_writes = 0;
    in_gain_writes = 0;
    last_in_gain_db = -1.0f;
    in_channel_gain_writes.clear();
    opens = 0;
    closes = 0;
    initializations = 0;
    deinitializations = 0;
    format = {};
    {
        std::lock_guard<std::mutex> lock(written_mutex);
        written.clear();
    }
}
}  // namespace fake_codec

inline int esp_codec_dev_open(esp_codec_dev_handle_t, esp_codec_dev_sample_info_t* format) {
    ++fake_codec::opens;
    if (fake_codec::fail_open_count > 0) {
        --fake_codec::fail_open_count;
        return -1;
    }
    if (fake_codec::required_sample_rate != 0 &&
        format->sample_rate != fake_codec::required_sample_rate) {
        return -1;
    }
    fake_codec::format = *format;
    fake_codec::open = true;
    return ESP_CODEC_DEV_OK;
}
inline int esp_codec_dev_close(esp_codec_dev_handle_t) {
    ++fake_codec::closes;
    fake_codec::open = false;
    fake_codec::last_in_gain_db = 0.0f;
    return ESP_CODEC_DEV_OK;
}
inline int esp_codec_dev_set_out_vol(esp_codec_dev_handle_t, int volume) {
    ++fake_codec::volume_writes;
    if (fake_codec::fail_volume_write_count > 0) {
        --fake_codec::fail_volume_write_count;
        return -1;
    }
    if (!fake_codec::open || fake_codec::fail_volume_write) return -1;
    fake_codec::volume = volume;
    return ESP_CODEC_DEV_OK;
}
inline int esp_codec_dev_write(esp_codec_dev_handle_t, void* data, int bytes) {
    fake_codec::InvokeOnWrite();
    if (!fake_codec::open.load()) return -1;
    const auto* samples = static_cast<const int16_t*>(data);
    std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
    fake_codec::written.insert(fake_codec::written.end(), samples, samples + bytes / sizeof(int16_t));
    return ESP_CODEC_DEV_OK;
}
inline int esp_codec_dev_read(esp_codec_dev_handle_t, void* data, int bytes) {
    if (!fake_codec::open || data == nullptr || bytes <= 0) return -1;
    if (!fake_codec::read_samples.empty()) {
        const size_t avail = fake_codec::read_samples.size() * sizeof(int16_t);
        const size_t copy_bytes = std::min(static_cast<size_t>(bytes), avail);
        std::memcpy(data, fake_codec::read_samples.data(), copy_bytes);
        if (copy_bytes < static_cast<size_t>(bytes)) {
            std::memset(static_cast<uint8_t*>(data) + copy_bytes, 0,
                        static_cast<size_t>(bytes) - copy_bytes);
        }
        fake_codec::read_samples.erase(
            fake_codec::read_samples.begin(),
            fake_codec::read_samples.begin() + static_cast<std::ptrdiff_t>(copy_bytes / sizeof(int16_t)));
        return ESP_CODEC_DEV_OK;
    }
    std::memset(data, 0, static_cast<size_t>(bytes));
    return ESP_CODEC_DEV_OK;
}
inline int esp_codec_dev_set_in_gain(esp_codec_dev_handle_t, float db) {
    ++fake_codec::in_gain_writes;
    if (!fake_codec::open || fake_codec::fail_in_gain_write) return -1;
    fake_codec::last_in_gain_db = db;
    return ESP_CODEC_DEV_OK;
}
inline int esp_codec_dev_set_in_channel_gain(esp_codec_dev_handle_t, uint16_t mask, float db) {
    fake_codec::in_channel_gain_writes.emplace_back(mask, db);
    if (!fake_codec::open || fake_codec::fail_in_channel_gain_write ||
        (fake_codec::fail_in_channel_gain_mask != 0 && mask == fake_codec::fail_in_channel_gain_mask)) {
        return -1;
    }
    fake_codec::last_in_gain_db = 0.0f;
    return ESP_CODEC_DEV_OK;
}
