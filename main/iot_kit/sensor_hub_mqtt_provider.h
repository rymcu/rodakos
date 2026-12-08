#pragma once

#include "iot_kit/sensor_hub_service.h"
#include "iot_kit/thing_capability.h"
#include "phone_os/mqtt_shadow_effects_handler.h"

namespace rodakos {

class SensorHubMqttProvider final : public MqttSensorStateProvider {
public:
    explicit SensorHubMqttProvider(const SensorHubService& hub) : hub_(hub) {}

    MqttTempHumidityReport ReadTempHumidity() override {
        const TempHumiditySnapshot snapshot = hub_.GetTempHumiditySnapshot();
        MqttTempHumidityReport report;
        report.present = true;
        report.valid = snapshot.status == SensorReadStatus::kOk;
        report.status = SensorReadStatusWireName(snapshot.status);
        report.model = CanonicalSensorModelLiteral(snapshot.model);
        report.address = CanonicalSensorAddressLiteral(snapshot.i2c_address);
        if (report.valid) {
            report.temperature_c = static_cast<double>(snapshot.temperature_c);
            report.humidity_rh = static_cast<double>(snapshot.humidity_rh);
        }
        return report;
    }

private:
    const SensorHubService& hub_;
};

}  // namespace rodakos
