#pragma once
#include <cstddef>
#include <cstdint>
namespace rodakos {
class AudioCodecInput {
public:
    enum class InputGainProfile {
        kUniform = -1,
        kAecReference0Db = 0,
        kAecReference3Db = 3,
        kAecReference6Db = 6,
        kAecReference9Db = 9,
        kAecReference10Db = 10,
    };
    AudioCodecInput();
    ~AudioCodecInput();
    bool Init();
    void Deinit();
    bool Open(uint32_t, uint16_t, uint16_t, int, uint16_t = 0);
    void Close();
    bool Read(void*, int);
    bool SetGain(int);
    bool OpenForOwner(const char*, int, uint32_t, uint16_t, uint16_t, int, uint16_t = 0,
                      InputGainProfile = InputGainProfile::kUniform);
    void CloseForOwner(const char*);
    bool ReadForOwner(const char*, void*, int);
    bool IsReady() const { return true; }
    bool IsFourSlotTdm() const { return four_slot; }
    bool four_slot = true;
    void (*fill_tdm)(int16_t*, size_t, size_t) = nullptr;
    bool IsOpen() const;
};
}
