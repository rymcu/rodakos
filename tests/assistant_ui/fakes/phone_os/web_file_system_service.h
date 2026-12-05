#pragma once
// Host fake: only the running/busy surface the Settings main page and USB disk dialog read.
namespace rodakos {
struct WebFileSystemServiceState {
    bool running = false;
    bool busy = false;
};
class WebFileSystemService {
public:
    bool IsRunning() const { return running; }
    WebFileSystemServiceState GetState() const { return {running, false}; }
    void Stop() { running = false; }
    bool running = false;
};
}  // namespace rodakos
