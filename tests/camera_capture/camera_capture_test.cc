#include "test_framework.h"
#include "host_runtime.h"
#include "../task_retirement/task_retirement_host.h"
#include "phone_os/camera_service.h"
#include "phone_os/jpeg_encode_gate.h"
#include "phone_os/task-retirement.h"
#include "rodakos_adapters/file_service.h"

#include <array>
#include <chrono>
#include <new>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <set>
#include <thread>

namespace {
using namespace rodakos;
using Bytes = std::vector<uint8_t>;
using Stage = CameraCaptureFailureStage;

struct Fixture {
    std::string root;
    JpegEncodeGate jpeg_gate;
    std::unique_ptr<FileService> files;
    std::unique_ptr<CameraService> camera;
    explicit Fixture(bool use_jpeg_gate = false) {
        char name[] = "/tmp/rodakos-camera-capture-XXXXXX";
        const char* path = mkdtemp(name);
        RODAK_CHECK(path != nullptr);
        root = path;
        camera_host::Reset(root);
        files.reset(CreateFileService());
        camera = std::make_unique<CameraService>(files.get(), use_jpeg_gate ? &jpeg_gate : nullptr);
    }
    ~Fixture() {
        camera_host::ClearNewFailures();
        camera.reset();
        camera_host::JoinTasks();
        files.reset();
        camera_host::Reset("");
        std::filesystem::remove_all(root);
    }
    void Preview(CameraService* target = nullptr) {
        if (target == nullptr) target = camera.get();
        RODAK_CHECK(target->StartPreview(2, 2));
        for (unsigned attempt = 0; attempt < 1000; ++attempt) {
            if (target->GetState().has_frame) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        throw std::runtime_error("fake camera did not deliver a preview frame");
    }
    std::string Save() {
        std::string path = "stale-output";
        RODAK_CHECK(camera->CapturePhoto(path));
        RODAK_CHECK_FALSE(path.empty());
        return path;
    }
    Bytes Read(const std::string& path) {
        std::ifstream input(root + path, std::ios::binary);
        RODAK_CHECK(input.good());
        return Bytes(std::istreambuf_iterator<char>(input), {});
    }
    size_t PhotoCount() const {
        const auto dir = std::filesystem::path(root) / "photos";
        if (!std::filesystem::exists(dir)) return 0;
        return static_cast<size_t>(std::distance(std::filesystem::directory_iterator(dir),
                                                std::filesystem::directory_iterator{}));
    }
};

class StorageWithoutErrno : public FileService {
public:
    bool Init() override { return true; }
    void Deinit() override {}
    bool IsMounted() const override { return true; }
    const char* GetMountPoint() const override { return "/sdcard"; }
    FileSystemType GetFileSystemType() const override { return FileSystemType::FATFS; }
    MediumType GetMediumType() const override { return MediumType::SDCard; }
    bool GetCapacity(Capacity&) override { return false; }
    bool ListDirectory(const std::string&, std::vector<FileEntry>&) override { return false; }
    bool ReadFile(const std::string&, Bytes&) override { return false; }
    bool WriteFile(const std::string&, const Bytes&, bool) override { return false; }
    bool DeleteFile(const std::string&) override { return false; }
    bool DeleteDirectory(const std::string&) override { return false; }
    bool Rename(const std::string&, const std::string&) override { return false; }
    size_t GetFileSize(const std::string&) override { return 0; }
    bool Exists(const std::string& path) override { return directory_exists && path == "/photos"; }
    bool CreateDirectory(const std::string&) override {
        mkdir_errno = errno;
        return false;
    }
    bool WriteNewFile(const std::string&, const Bytes&) override {
        write_errno = errno;
        return false;
    }

    bool directory_exists = false;
    int mkdir_errno = -1;
    int write_errno = -1;
};
}

RODAK_TEST("camera reports a saved path only after real exclusive file output succeeds") {
    Fixture f; f.Preview();
    const auto saved = f.Save();
    RODAK_CHECK_EQ(f.Read(saved), camera_host::EncodedBytes());
    const auto state = f.camera->GetState();
    RODAK_CHECK_EQ(state.last_saved_path, saved);
    RODAK_CHECK(state.last_error.empty());
    RODAK_CHECK(state.preview_running);
    RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
}

RODAK_TEST("missing camera frame or file service never publishes stale caller output") {
    Fixture f;
    std::string path = "/photos/old.jpg";
    const auto no_frame = f.camera->CapturePhotoWithOutcome(path);
    RODAK_CHECK_FALSE(no_frame.ok);
    RODAK_CHECK(no_frame.stage == Stage::kNoFrame);
    RODAK_CHECK(path.empty());
    RODAK_CHECK(f.camera->GetState().last_saved_path.empty());
    CameraService no_files(nullptr);
    f.Preview(&no_files);
    path = "/photos/old.jpg";
    const auto no_storage = no_files.CapturePhotoWithOutcome(path);
    RODAK_CHECK_FALSE(no_storage.ok);
    RODAK_CHECK(no_storage.stage == Stage::kStorageUnavailable);
    RODAK_CHECK_EQ(no_storage.native_error, ENODEV);
    RODAK_CHECK(path.empty());
    RODAK_CHECK_EQ(no_files.last_error(), "File service is not available");
    RODAK_CHECK_EQ(f.PhotoCount(), 0u);
}

RODAK_TEST("encoder and input allocation failures preserve prior success and allow retry") {
    Fixture f; f.Preview(); const auto saved = f.Save();
    std::atomic<bool>* failures[] = {&camera_host::fail_encoder_open, &camera_host::fail_encoder_process,
                                   &camera_host::empty_encoded, &camera_host::fail_allocation};
    for (auto* failure : failures) {
        *failure = true;
        std::string path = saved;
        RODAK_CHECK_FALSE(f.camera->CapturePhoto(path));
        RODAK_CHECK(path.empty());
        RODAK_CHECK_EQ(f.camera->GetState().last_saved_path, saved);
        RODAK_CHECK_FALSE(f.camera->last_error().empty());
        RODAK_CHECK_EQ(f.PhotoCount(), 1u);
        RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
        *failure = false;
    }
    RODAK_CHECK_NE(f.Save(), saved);
    RODAK_CHECK_EQ(f.Read(saved), camera_host::EncodedBytes());
}

RODAK_TEST("JPEG failures identify the stage and report once before freeing live scratch") {
    Fixture f; f.Preview();
    struct Fault {
        Stage stage;
        int error;
        unsigned buffers_at_failure;
        unsigned encoders_at_failure;
    };
    const Fault faults[] = {
        {Stage::kJpegInputAlloc, ENOMEM, 0, 0},
        {Stage::kJpegEncoderOpen, -1, 1, 0},
        {Stage::kJpegEncoderOpen, ENOMEM, 1, 0},
        {Stage::kJpegOutputAlloc, ENOMEM, 1, 1},
        {Stage::kJpegEncodeProcess, -1, 2, 1},
        {Stage::kJpegCompactAlloc, ENOMEM, 1, 0},
    };
    for (size_t i = 0; i < std::size(faults); ++i) {
        unsigned reports = 0, buffers = 0, encoders = 0;
        camera_host::caller_log_hook = [&](const char* format) {
            if (std::strstr(format, "Capture failed: stage=") == nullptr) return;
            ++reports;
            buffers = camera_host::aligned_buffers;
            encoders = camera_host::encoder_handles;
        };
        camera_host::fail_allocation = i == 0;
        camera_host::fail_encoder_open = i == 1;
        camera_host::fail_encoder_open_oom = i == 2;
        camera_host::fail_aligned_size = i == 3 ? 96 * 1024 : 0;
        camera_host::fail_encoder_process = i == 4;
        if (i == 5) camera_host::FailNew(8, 1, 1, camera_host::AllocationThread::kCaller);
        std::string path = "stale";
        const auto outcome = f.camera->CapturePhotoWithOutcome(path);
        camera_host::ClearNewFailures();
        camera_host::caller_log_hook = {};

        RODAK_CHECK_FALSE(outcome.ok);
        RODAK_CHECK(outcome.stage == faults[i].stage);
        RODAK_CHECK_EQ(outcome.native_error, faults[i].error);
        RODAK_CHECK_EQ(reports, 1u);
        RODAK_CHECK_EQ(buffers, faults[i].buffers_at_failure);
        RODAK_CHECK_EQ(encoders, faults[i].encoders_at_failure);
        RODAK_CHECK_EQ(camera_host::aligned_buffers.load(), 0u);
        RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
        RODAK_CHECK(path.empty());
    }
    RODAK_CHECK_EQ(camera_host::unscoped_encoder_calls.load(), 0u);
    RODAK_CHECK_EQ(f.PhotoCount(), 0u);
}

RODAK_TEST("mount and directory creation failures leave no saved result and can retry") {
    Fixture f; f.Preview();
    camera_host::fail_mount = true;
    std::string path = "old";
    const auto mount = f.camera->CapturePhotoWithOutcome(path);
    RODAK_CHECK_FALSE(mount.ok);
    RODAK_CHECK(mount.stage == Stage::kStorageUnavailable);
    RODAK_CHECK_EQ(mount.native_error, ENODEV);
    RODAK_CHECK(path.empty());
    RODAK_CHECK_EQ(f.camera->last_error(), "SD card is not available");
    camera_host::fail_mount = false;
    camera_host::fail_directory = true;
    camera_host::caller_log_hook = [](const char* format) {
        if (std::strstr(format, "Failed to create directory") != nullptr) errno = EBADF;
    };
    const auto directory = f.camera->CapturePhotoWithOutcome(path);
    RODAK_CHECK_FALSE(directory.ok);
    RODAK_CHECK(directory.stage == Stage::kDirectoryFailed);
    RODAK_CHECK_EQ(directory.native_error, EACCES);
    RODAK_CHECK(path.empty());
    RODAK_CHECK_EQ(f.camera->last_error(), "Failed to create /photos on SD card");
    RODAK_CHECK(f.camera->GetState().last_saved_path.empty());
    RODAK_CHECK_EQ(f.PhotoCount(), 0u);
    RODAK_CHECK_FALSE(f.Save().empty());
}

RODAK_TEST("short write flush and close failures cannot report photos or damage a prior photo") {
    for (unsigned fault = 0; fault < 3; ++fault) {
        Fixture f; f.Preview(); const auto previous = f.Save();
        if (fault == 0) camera_host::fail_write = true;
        if (fault == 1) camera_host::fail_flush = true;
        if (fault == 2) camera_host::fail_close = true;
        std::string path = previous;
        camera_host::caller_log_hook = [](const char* format) {
            if (std::strstr(format, "Failed to save new file") != nullptr) errno = EBADF;
        };
        const auto result = f.camera->CapturePhotoWithOutcome(path);
        RODAK_CHECK_FALSE(result.ok);
        RODAK_CHECK(result.stage == Stage::kWriteFailed);
        RODAK_CHECK_EQ(result.native_error, fault == 2 ? EIO : ENOSPC);
        RODAK_CHECK(path.empty());
        RODAK_CHECK_EQ(f.camera->GetState().last_saved_path, previous);
        RODAK_CHECK_EQ(f.camera->last_error(), "Failed to save photo");
        RODAK_CHECK_EQ(f.Read(previous), camera_host::EncodedBytes());
        RODAK_CHECK_EQ(f.PhotoCount(), 1u);
        const auto retried = f.Save();
        RODAK_CHECK_NE(retried, previous);
        RODAK_CHECK_EQ(f.Read(retried), camera_host::EncodedBytes());
        RODAK_CHECK(f.camera->last_error().empty());
    }
}

RODAK_TEST("storage implementations that omit errno cannot leak the lookup ENOENT") {
    Fixture f;
    StorageWithoutErrno storage;
    CameraService camera(&storage);
    f.Preview(&camera);
    std::string path;

    const auto directory = camera.CapturePhotoWithOutcome(path);
    RODAK_CHECK_FALSE(directory.ok);
    RODAK_CHECK(directory.stage == Stage::kDirectoryFailed);
    RODAK_CHECK_EQ(directory.native_error, EIO);
    RODAK_CHECK_EQ(storage.mkdir_errno, 0);
    RODAK_CHECK_EQ(storage.write_errno, -1);
    RODAK_CHECK(path.empty());

    storage.directory_exists = true;
    const auto write = camera.CapturePhotoWithOutcome(path);
    RODAK_CHECK_FALSE(write.ok);
    RODAK_CHECK(write.stage == Stage::kWriteFailed);
    RODAK_CHECK_EQ(write.native_error, EIO);
    RODAK_CHECK_EQ(storage.write_errno, 0);
    RODAK_CHECK(path.empty());
}

RODAK_TEST("a stat EIO stops directory and filename selection without creating anything") {
    Fixture f; f.Preview();
    camera_host::lookup_fault = camera_host::LookupFault::kDirectory;
    std::string path;
    const auto directory = f.camera->CapturePhotoWithOutcome(path);
    RODAK_CHECK_FALSE(directory.ok);
    RODAK_CHECK(directory.stage == Stage::kDirectoryFailed);
    RODAK_CHECK_EQ(directory.native_error, EIO);
    RODAK_CHECK_EQ(camera_host::lookup_failures.load(), 1u);
    RODAK_CHECK_EQ(camera_host::photo_mkdir_calls.load(), 0u);
    RODAK_CHECK_EQ(camera_host::exclusive_create_calls.load(), 0u);
    RODAK_CHECK(path.empty());

    camera_host::lookup_fault = camera_host::LookupFault::kNone;
    const auto previous = f.Save();
    camera_host::lookup_fault = camera_host::LookupFault::kFilename;
    const auto filename = f.camera->CapturePhotoWithOutcome(path);
    RODAK_CHECK_FALSE(filename.ok);
    RODAK_CHECK(filename.stage == Stage::kPathSelectionFailed);
    RODAK_CHECK_EQ(filename.native_error, EIO);
    RODAK_CHECK_EQ(camera_host::lookup_failures.load(), 2u);
    RODAK_CHECK_EQ(camera_host::photo_mkdir_calls.load(), 1u);
    RODAK_CHECK_EQ(camera_host::exclusive_create_calls.load(), 1u);
    RODAK_CHECK(path.empty());
    RODAK_CHECK_EQ(f.camera->GetState().last_saved_path, previous);
    RODAK_CHECK_EQ(f.Read(previous), camera_host::EncodedBytes());

    camera_host::lookup_fault = camera_host::LookupFault::kNone;
    const auto success = f.camera->CapturePhotoWithOutcome(path);
    RODAK_CHECK(success.ok);
    RODAK_CHECK(success.stage == Stage::kNone);
    RODAK_CHECK_EQ(success.native_error, 0);
    RODAK_CHECK_NE(path, previous);
}

RODAK_TEST("stat failures without errno are EIO even with a stale ENOENT") {
    Fixture f;
    RODAK_CHECK(f.files->Init());
    camera_host::lookup_fault = camera_host::LookupFault::kDirectoryWithoutErrno;
    for (const int incoming_error : {0, ENOENT}) {
        int error = 0;
        errno = incoming_error;
        const auto status = f.files->LookupPath("/photos", &error);
        RODAK_CHECK(status == PathLookupStatus::kError);
        RODAK_CHECK_EQ(error, EIO);
        RODAK_CHECK_EQ(errno, EIO);

        errno = incoming_error;
        RODAK_CHECK_FALSE(f.files->CreateDirectory("/photos"));
        RODAK_CHECK_EQ(errno, EIO);
    }
    RODAK_CHECK_EQ(camera_host::photo_mkdir_calls.load(), 0u);
    RODAK_CHECK_EQ(camera_host::lookup_failures.load(), 4u);
}

RODAK_TEST("a concurrent external create is preserved and the next capture chooses a new path") {
    Fixture f; f.Preview();
    camera_host::collide_on_create = true;
    std::string path = "stale-output";
    RODAK_CHECK_FALSE(f.camera->CapturePhoto(path));
    RODAK_CHECK(path.empty());
    RODAK_CHECK(f.camera->GetState().last_saved_path.empty());
    RODAK_CHECK_FALSE(camera_host::collision_path.empty());
    const auto collided = camera_host::collision_path.substr(f.root.size());
    const std::string expected = "existing-photo";
    RODAK_CHECK_EQ(f.Read(collided), Bytes(expected.begin(), expected.end()));
    const auto retry = f.Save();
    RODAK_CHECK_NE(retry, collided);
    RODAK_CHECK_EQ(f.PhotoCount(), 2u);
    RODAK_CHECK_EQ(f.Read(collided), Bytes(expected.begin(), expected.end()));
}

RODAK_TEST("in-flight storage never publishes a candidate path as an already saved photo") {
    Fixture f; f.Preview(); const auto previous = f.Save();
    std::promise<void> entered, release;
    const auto gate = release.get_future().share();
    camera_host::write_hook = [&]() { entered.set_value(); gate.wait(); };
    std::string pending = "stale-output";
    auto save = std::async(std::launch::async, [&]() { return f.camera->CapturePhoto(pending); });
    entered.get_future().wait();
    const bool no_result = pending.empty();
    const auto snapshot = f.camera->GetState();
    release.set_value();
    const bool saved = save.get();
    camera_host::write_hook = {};
    RODAK_CHECK(no_result);
    RODAK_CHECK_EQ(snapshot.last_saved_path, previous);
    RODAK_CHECK(saved);
    RODAK_CHECK_EQ(f.camera->GetState().last_saved_path, pending);
    RODAK_CHECK_EQ(f.Read(pending), camera_host::EncodedBytes());
}

RODAK_TEST("concurrent captures with frozen time keep distinct complete photos") {
    Fixture f; f.Preview();
    const auto original = f.Save();
    std::vector<std::future<std::string>> captures;
    for (unsigned index = 0; index < 8; ++index) {
        captures.push_back(std::async(std::launch::async, [&]() {
            std::string path;
            if (!f.camera->CapturePhoto(path)) throw std::runtime_error("concurrent capture failed");
            return path;
        }));
    }
    std::set<std::string> paths{original};
    for (auto& result : captures) paths.insert(result.get());
    RODAK_CHECK_EQ(paths.size(), 9u);
    RODAK_CHECK_EQ(f.PhotoCount(), 9u);
    for (const auto& path : paths) RODAK_CHECK_EQ(f.Read(path), camera_host::EncodedBytes());
    RODAK_CHECK(paths.count(f.camera->GetState().last_saved_path) != 0);
    RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
}

RODAK_TEST("camera destruction drains an in-flight save before deleting service state") {
    Fixture f; f.Preview();
    std::promise<void> entered, release;
    const auto gate = release.get_future().share();
    camera_host::write_hook = [&]() { entered.set_value(); gate.wait(); };
    auto* camera = f.camera.release();
    std::string saved_path;
    auto save = std::async(std::launch::async, [&]() { return camera->CapturePhoto(saved_path); });
    entered.get_future().wait();
    auto destroy = std::async(std::launch::async, [camera]() { delete camera; });
    const bool waited = destroy.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout;
    release.set_value();
    const bool saved = save.get();
    destroy.get();
    camera_host::write_hook = {};
    camera_host::JoinTasks();
    RODAK_CHECK(waited);
    RODAK_CHECK(saved);
    RODAK_CHECK_EQ(f.Read(saved_path), camera_host::EncodedBytes());
    RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 0u);
}

RODAK_TEST("two camera services sharing storage serialize name selection and exclusive creation") {
    Fixture f; f.Preview();
    CameraService second(f.files.get()); f.Preview(&second);
    auto one = std::async(std::launch::async, [&]() { return f.Save(); });
    std::string second_path;
    RODAK_CHECK(second.CapturePhoto(second_path));
    const auto first_path = one.get();
    RODAK_CHECK_NE(first_path, second_path);
    RODAK_CHECK_EQ(f.Read(first_path), camera_host::EncodedBytes());
    RODAK_CHECK_EQ(f.Read(second_path), camera_host::EncodedBytes());
    RODAK_CHECK_EQ(f.PhotoCount(), 2u);
}

RODAK_TEST("destruction drains a JPEG callback capture without taking its save lock first") {
    Fixture f; f.Preview();
    std::promise<void> entered, release;
    const auto gate = release.get_future().share();
    camera_host::write_hook = [&]() { entered.set_value(); gate.wait(); };
    auto* camera = f.camera.release();
    std::atomic<bool> saved{false};
    std::string path;
    RODAK_CHECK(camera->StartJpegStream(30, [&](Bytes&&, uint32_t, int64_t) {
        saved = camera->CapturePhoto(path);
    }));
    entered.get_future().wait();
    auto destroy = std::async(std::launch::async, [camera]() { delete camera; });
    const bool waited = destroy.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout;
    release.set_value();
    destroy.get();
    camera_host::write_hook = {};
    camera_host::JoinTasks();
    RODAK_CHECK(waited);
    RODAK_CHECK(saved.load());
    RODAK_CHECK_EQ(f.Read(path), camera_host::EncodedBytes());
    RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 0u);
}

RODAK_TEST("capture retries preserve local and remote preview leases and release fake hardware") {
    Fixture f; f.Preview();
    RODAK_CHECK(f.camera->StartPreview(CameraService::PreviewOwner::kRemote, 2, 2));
    camera_host::fail_flush = true;
    std::string path;
    RODAK_CHECK_FALSE(f.camera->CapturePhoto(path));
    RODAK_CHECK_FALSE(f.Save().empty());
    f.camera->StopPreview(CameraService::PreviewOwner::kLocal);
    RODAK_CHECK(f.camera->GetState().preview_running);
    RODAK_CHECK(f.camera->GetState().has_frame);
    RODAK_CHECK(camera_host::preview_frame_bytes.load() >= 8u);
    f.camera->StopPreview(CameraService::PreviewOwner::kRemote);
    camera_host::JoinTasks();
    RODAK_CHECK_FALSE(f.camera->GetState().preview_running);
    RODAK_CHECK_FALSE(f.camera->GetState().has_frame);
    RODAK_CHECK_EQ(camera_host::preview_frame_bytes.load(), 0u);
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 0u);
    RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
}

RODAK_TEST("final preview stop releases its owned pixels and rejects stale capture before restart") {
    Fixture f; f.Preview();
    CameraFrame snapshot;
    RODAK_CHECK(f.camera->GetLatestFrame(snapshot));
    const auto pixels = snapshot.rgb565;
    RODAK_CHECK_EQ(pixels.size(), 8u);
    RODAK_CHECK(camera_host::preview_frame_bytes.load() >= pixels.size());

    f.camera->StopPreview();
    camera_host::JoinTasks();
    RODAK_CHECK_FALSE(f.camera->GetState().has_frame);
    RODAK_CHECK_EQ(camera_host::preview_frame_bytes.load(), 0u);
    CameraFrame stopped_frame;
    RODAK_CHECK_FALSE(f.camera->GetLatestFrame(stopped_frame));
    Bytes jpeg{1, 2, 3};
    RODAK_CHECK_FALSE(f.camera->CaptureJpeg(jpeg));
    RODAK_CHECK(jpeg.empty());
    RODAK_CHECK_EQ(snapshot.rgb565, pixels);

    f.Preview();
    RODAK_CHECK(f.camera->GetLatestFrame(stopped_frame));
    RODAK_CHECK_EQ(stopped_frame.rgb565, pixels);
    RODAK_CHECK(f.camera->CaptureJpeg(jpeg));
    f.camera->StopPreview();
    camera_host::JoinTasks();
    RODAK_CHECK_EQ(camera_host::preview_frame_bytes.load(), 0u);
}

RODAK_TEST("stopping a remote preview owner retains the local owner's live frame") {
    Fixture f; f.Preview();
    RODAK_CHECK(f.camera->StartPreview(CameraService::PreviewOwner::kRemote, 2, 2));
    f.camera->StopPreview(CameraService::PreviewOwner::kRemote);
    CameraFrame frame;
    RODAK_CHECK(f.camera->GetState().preview_running);
    RODAK_CHECK(f.camera->GetLatestFrame(frame));
    RODAK_CHECK(camera_host::preview_frame_bytes.load() >= 8u);
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 2u);
    f.camera->StopPreview(CameraService::PreviewOwner::kRemote);
    RODAK_CHECK(f.camera->GetLatestFrame(frame));
    f.camera->StopPreview();
    camera_host::JoinTasks();
    RODAK_CHECK_FALSE(f.camera->GetLatestFrame(frame));
    RODAK_CHECK_EQ(camera_host::preview_frame_bytes.load(), 0u);
}

RODAK_TEST("unexpected dequeue failure revokes both preview leases and releases the last frame") {
    Fixture f; f.Preview();
    RODAK_CHECK(f.camera->StartPreview(CameraService::PreviewOwner::kRemote, 2, 2));
    camera_host::fail_dequeue = true;
    for (unsigned attempt = 0; attempt < 1000 && f.camera->GetState().preview_running; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    RODAK_CHECK_FALSE(f.camera->GetState().preview_running);
    camera_host::JoinTasks();
    RODAK_CHECK_FALSE(f.camera->GetState().has_frame);
    RODAK_CHECK_EQ(camera_host::preview_frame_bytes.load(), 0u);
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 0u);
    RODAK_CHECK(f.camera->last_error().find("dequeue failed") != std::string::npos);
    CameraFrame frame;
    RODAK_CHECK_FALSE(f.camera->GetLatestFrame(frame));

    camera_host::fail_dequeue = false;
    f.Preview();
    f.camera->StopPreview();
    camera_host::JoinTasks();
    RODAK_CHECK_FALSE(f.camera->GetState().preview_running);
    RODAK_CHECK_EQ(camera_host::preview_frame_bytes.load(), 0u);
}

RODAK_TEST("concurrent frame readers own their copies across final preview stop") {
    Fixture f; f.Preview();
    std::atomic<bool> done{false}, valid{true};
    std::atomic<unsigned> snapshots{0};
    auto reader = std::async(std::launch::async, [&]() {
        while (!done) {
            CameraFrame frame;
            if (f.camera->GetLatestFrame(frame)) {
                ++snapshots;
                std::this_thread::yield();
                if (frame.width != 2 || frame.height != 2 || frame.rgb565 != Bytes(8, 0xff)) {
                    valid = false;
                }
            }
        }
    });
    while (snapshots == 0) std::this_thread::yield();
    f.camera->StopPreview();
    bool rejected_stale_frame = true;
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        CameraFrame frame;
        rejected_stale_frame &= !f.camera->GetLatestFrame(frame);
    }
    done = true;
    reader.get();
    camera_host::JoinTasks();
    RODAK_CHECK(valid.load());
    RODAK_CHECK(rejected_stale_frame);
    RODAK_CHECK_EQ(camera_host::preview_frame_bytes.load(), 0u);
}

RODAK_TEST("preview stop waits for the worker's final service access before publishing completion") {
    Fixture f; f.Preview();
    std::promise<void> entered, release;
    const auto entered_future = entered.get_future();
    const auto gate = release.get_future().share();
    camera_host::preview_state_query_hook = [&]() { entered.set_value(); gate.wait(); };
    auto stop = std::async(std::launch::async, [&]() { f.camera->StopPreview(); });
    const bool reached_tail = entered_future.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    const bool waited = stop.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout;
    release.set_value();
    stop.get();
    camera_host::JoinTasks();
    camera_host::preview_state_query_hook = {};
    RODAK_CHECK(reached_tail);
    RODAK_CHECK(waited);
    RODAK_CHECK_EQ(camera_host::preview_frame_bytes.load(), 0u);
}

RODAK_TEST("camera destruction revokes every preview lease before deleting service state") {
    Fixture f; f.Preview();
    RODAK_CHECK(f.camera->StartPreview(CameraService::PreviewOwner::kRemote, 2, 2));
    f.camera->StopPreview(CameraService::PreviewOwner::kLocal);
    RODAK_CHECK(f.camera->GetState().preview_running);
    f.camera.reset();
    camera_host::JoinTasks();
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 0u);
}

RODAK_TEST("file service write leases reject overlapping mutators without blocking reads") {
    Fixture f;
    RODAK_CHECK(f.files->Init());
    RODAK_CHECK(f.files->CreateDirectory("/recordings"));
    std::promise<void> entered, release;
    const auto gate = release.get_future().share();
    auto lease = std::async(std::launch::async, [&]() {
        return f.files->WithWriteLease("/recordings/clip.wav", [&]() {
            entered.set_value();
            gate.wait();
            return true;
        });
    });
    entered.get_future().wait();
    RODAK_CHECK_FALSE(f.files->WriteNewFile("/recordings/clip.wav", {1, 2}));
    RODAK_CHECK_EQ(errno, EBUSY);
    RODAK_CHECK_FALSE(f.files->DeleteDirectory("/recordings"));
    RODAK_CHECK_EQ(errno, EBUSY);
    RODAK_CHECK(f.files->Exists("/recordings"));
    release.set_value();
    RODAK_CHECK(lease.get());
    RODAK_CHECK(f.files->WriteNewFile("/recordings/clip.wav", {1, 2}));
}

RODAK_TEST("directory read without a mounted device clears stale entries and reports ENODEV") {
    Fixture f;
    std::vector<FileEntry> entries{{"stale", "/stale", false, 0, 0}};
    errno = ENOENT;
    RODAK_CHECK_FALSE(f.files->ListDirectory("/", entries));
    RODAK_CHECK_EQ(errno, ENODEV);
    RODAK_CHECK(entries.empty());
}

RODAK_TEST("directory reader preserves missing-directory errno through adapter logging") {
    Fixture f;
    RODAK_CHECK(f.files->Init());
    std::vector<FileEntry> entries{{"stale", "/stale", false, 0, 0}};
    errno = EBUSY;
    RODAK_CHECK_FALSE(f.files->ListDirectory("/missing-folder", entries));
    RODAK_CHECK_EQ(errno, ENOENT);
    RODAK_CHECK(entries.empty());
}

namespace {
template <typename F> bool WaitFor(F&& predicate) {
    for (unsigned attempt = 0; attempt < 1000; ++attempt) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return predicate();
}
using AllocationThread = camera_host::AllocationThread;
}

RODAK_TEST("a zero-height camera frame preserves the displayed pixels and skips JPEG allocation") {
    Fixture f;
    camera_host::zero_frame_height = true;
    f.Preview();

    CameraFrame displayed{1, 1, 2, {0xab, 0xcd}, 123, 0};
    const auto* const pixels = displayed.rgb565.data();
    RODAK_CHECK(f.camera->CopyLatestFrameIfNewer(displayed.sequence, displayed) ==
                FrameCopyStatus::kUnavailable);
    RODAK_CHECK_EQ(displayed.rgb565.data(), pixels);
    RODAK_CHECK_EQ(displayed.rgb565, (Bytes{0xab, 0xcd}));
    RODAK_CHECK_EQ(displayed.width, 1);
    RODAK_CHECK_EQ(displayed.height, 1);
    RODAK_CHECK_EQ(displayed.stride, 2);
    RODAK_CHECK_EQ(displayed.timestamp_us, 123);
    RODAK_CHECK_EQ(displayed.sequence, 0u);

    camera_host::fail_allocation = true;
    std::string path;
    const auto outcome = f.camera->CapturePhotoWithOutcome(path);
    RODAK_CHECK_FALSE(outcome.ok);
    RODAK_CHECK(outcome.stage == Stage::kNoFrame);
    RODAK_CHECK_EQ(outcome.native_error, 0);
    RODAK_CHECK(path.empty());
}

RODAK_TEST("sequence-aware preview copies reuse storage and preserve the previous frame on OOM") {
    Fixture f;
    CameraFrame frame;
    RODAK_CHECK(f.camera->CopyLatestFrameIfNewer(0, frame) == FrameCopyStatus::kUnavailable);
    f.Preview();
    RODAK_CHECK(f.camera->CopyLatestFrameIfNewer(0, frame) == FrameCopyStatus::kUpdated);
    auto* const pixels = frame.rgb565.data();
    const auto capacity = frame.rgb565.capacity();
    const auto sequence = frame.sequence;
    RODAK_CHECK(WaitFor([&] { return f.camera->GetState().frame_count > sequence; }));
    camera_host::pause_frames = true;
    RODAK_CHECK(WaitFor([] { return camera_host::frames_paused.load(); }));

    camera_host::FailNew(SIZE_MAX, 1, 1, AllocationThread::kCaller);
    const auto updated = f.camera->CopyLatestFrameIfNewer(sequence, frame);
    const auto unchanged = f.camera->CopyLatestFrameIfNewer(frame.sequence, frame);
    camera_host::ClearNewFailures();
    RODAK_CHECK(updated == FrameCopyStatus::kUpdated);
    RODAK_CHECK(unchanged == FrameCopyStatus::kUnchanged);
    RODAK_CHECK_NE(frame.sequence, sequence);
    RODAK_CHECK_EQ(frame.rgb565.data(), pixels);
    RODAK_CHECK_EQ(frame.rgb565.capacity(), capacity);
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 0u);

    CameraFrame previous{1, 1, 2, {0xab, 0xcd}, 123, 0};
    auto* const previous_pixels = previous.rgb565.data();
    camera_host::FailNew(SIZE_MAX, 1, 1, AllocationThread::kCaller);
    const auto failed = f.camera->CopyLatestFrameIfNewer(previous.sequence, previous);
    camera_host::ClearNewFailures();
    RODAK_CHECK(failed == FrameCopyStatus::kAllocationFailed);
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 1u);
    RODAK_CHECK_EQ(previous.rgb565.data(), previous_pixels);
    RODAK_CHECK_EQ(previous.rgb565, (Bytes{0xab, 0xcd}));
    RODAK_CHECK_EQ(previous.width, 1);
    RODAK_CHECK_EQ(previous.height, 1);
    RODAK_CHECK_EQ(previous.stride, 2);
    RODAK_CHECK_EQ(previous.timestamp_us, 123);
    RODAK_CHECK_EQ(previous.sequence, 0u);
    RODAK_CHECK(f.camera->CopyLatestFrameIfNewer(previous.sequence, previous) == FrameCopyStatus::kUpdated);
    RODAK_CHECK_EQ(previous.rgb565, frame.rgb565);
}

RODAK_TEST("a preview allocation failure cannot replace an earlier shutter outcome") {
    Fixture f;
    camera_host::FailNew(8, 1, SIZE_MAX, AllocationThread::kPreview);
    RODAK_CHECK(f.camera->StartPreview());
    std::string path;
    const auto shutter = f.camera->CapturePhotoWithOutcome(path);
    const bool preview_oom = WaitFor([&] { return f.camera->last_error() == "Camera OOM"; });
    camera_host::ClearNewFailures();
    RODAK_CHECK(preview_oom);
    RODAK_CHECK_FALSE(shutter.ok);
    RODAK_CHECK(shutter.stage == Stage::kNoFrame);
    RODAK_CHECK_EQ(shutter.native_error, 0);
    RODAK_CHECK(path.empty());
}

RODAK_TEST("a waiting shutter takes the next permit while stream attempts skip") {
    JpegEncodeGate gate;
    auto active = gate.TryAcquireStream();
    RODAK_CHECK(active);
    RODAK_CHECK_FALSE(gate.TryAcquireStream());
    RODAK_CHECK_FALSE(gate.AcquirePriority(1));
    std::promise<void> waiting, entered, release;
    auto released = release.get_future();
    auto shutter = std::async(std::launch::async, [&]() {
        waiting.set_value();
        auto permit = gate.AcquirePriority(1000);
        entered.set_value();
        released.wait();
        return static_cast<bool>(permit);
    });
    waiting.get_future().wait();
    auto priority_entered = entered.get_future();
    const bool waited = priority_entered.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout;
    active = {};
    const bool stream_skipped = !gate.TryAcquireStream();
    const bool acquired = priority_entered.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    const bool skipped_while_active = !gate.TryAcquireStream();
    release.set_value();
    const bool priority_owned = shutter.get();
    RODAK_CHECK(waited);
    RODAK_CHECK(stream_skipped);
    RODAK_CHECK(acquired);
    RODAK_CHECK(skipped_while_active);
    RODAK_CHECK(priority_owned);
    auto next = gate.TryAcquireStream();
    auto moved = std::move(next);
    RODAK_CHECK(moved);
    RODAK_CHECK_FALSE(next);
    RODAK_CHECK_FALSE(gate.TryAcquireStream());
}

RODAK_TEST("camera gate timeout skips encoding and permits recover before the SD write") {
    Fixture f(true); f.Preview();
    auto active = f.jpeg_gate.TryAcquireStream();
    RODAK_CHECK(active);
    std::string path = "old";
    const auto timeout = f.camera->CapturePhotoWithOutcome(path);
    RODAK_CHECK_FALSE(timeout.ok);
    RODAK_CHECK(timeout.stage == Stage::kGateTimeout);
    RODAK_CHECK_EQ(timeout.native_error, ETIMEDOUT);
    RODAK_CHECK_EQ(camera_host::exclusive_create_calls.load(), 0u);
    RODAK_CHECK(path.empty());
    active = {};

    bool gate_free_during_write = false;
    camera_host::write_hook = [&]() {
        // Encoder is closed before the SD write; the shared RGB888 input and JPEG output
        // scratch buffers stay leased while preview is active.
        gate_free_during_write = static_cast<bool>(f.jpeg_gate.TryAcquireStream()) &&
                                 camera_host::aligned_buffers == 2 && camera_host::encoder_handles == 0;
    };
    RODAK_CHECK(f.camera->CapturePhotoWithOutcome(path).ok);
    camera_host::write_hook = {};
    RODAK_CHECK(gate_free_during_write);
    RODAK_CHECK_FALSE(path.empty());

    // Subsequent shutter reuses both the shared RGB888 input and JPEG output buffers.
    camera_host::fail_allocation = true;
    std::string second_path;
    RODAK_CHECK(f.camera->CapturePhotoWithOutcome(second_path).ok);
    camera_host::fail_allocation = false;
    RODAK_CHECK_FALSE(second_path.empty());
    f.camera->StopPreview();
    RODAK_CHECK_EQ(camera_host::aligned_buffers.load(), 0u);
}

RODAK_TEST("camera JPEG stream skips a held gate and releases it before callback") {
    Fixture f(true); f.Preview();
    auto active = f.jpeg_gate.AcquirePriority(0);
    RODAK_CHECK(active);
    std::atomic<unsigned> delivered{0};
    std::atomic<bool> permit_available{false};
    RODAK_CHECK(f.camera->StartJpegStream(30, [&](Bytes&&, uint32_t, int64_t) {
        permit_available = static_cast<bool>(f.jpeg_gate.TryAcquireStream()) &&
                           camera_host::aligned_buffers == 2 && camera_host::encoder_handles == 0;
        ++delivered;
    }));
    std::this_thread::sleep_for(std::chrono::milliseconds(75));
    const bool skipped = delivered == 0;
    active = {};
    const bool resumed = WaitFor([&] { return delivered > 0; });
    f.camera->StopJpegStream();
    f.camera->StopPreview();
    RODAK_CHECK(skipped);
    RODAK_CHECK(resumed);
    RODAK_CHECK(permit_available);
    RODAK_CHECK_EQ(camera_host::aligned_buffers.load(), 0u);
}

RODAK_TEST("preview allocation failures requeue buffers and recover without revoking owners") {
    Fixture f;
    camera_host::FailNew(8, 1, SIZE_MAX, AllocationThread::kPreview);
    RODAK_CHECK(f.camera->StartPreview(CameraService::PreviewOwner::kLocal, 2, 2));
    RODAK_CHECK(f.camera->StartPreview(CameraService::PreviewOwner::kRemote, 2, 2));
    RODAK_CHECK(WaitFor([] { return camera_host::new_failures >= 3; }));
    RODAK_CHECK(f.camera->GetState().preview_running);
    RODAK_CHECK_FALSE(f.camera->GetState().has_frame);
    RODAK_CHECK_EQ(f.camera->last_error(), "Camera OOM");
    f.camera->StopPreview(CameraService::PreviewOwner::kLocal);
    RODAK_CHECK(f.camera->GetState().preview_running);
    camera_host::ClearNewFailures();
    RODAK_CHECK(WaitFor([&] { return f.camera->GetState().has_frame; }));
    CameraFrame held;
    RODAK_CHECK(f.camera->GetLatestFrame(held));
    const auto original = held.rgb565;
    // Steady-state preview frames reuse latest_frame_.rgb565 in place without new allocations.
    camera_host::FailNew(8, 1, SIZE_MAX, AllocationThread::kPreview);
    const auto count = f.camera->GetState().frame_count;
    RODAK_CHECK(WaitFor([&] { return f.camera->GetState().frame_count >= count + 3; }));
    camera_host::ClearNewFailures();
    f.camera->StopPreview(CameraService::PreviewOwner::kRemote);
    camera_host::JoinTasks();
    RODAK_CHECK_EQ(held.rgb565, original);
    RODAK_CHECK_EQ(camera_host::preview_frame_bytes.load(), 0u);
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 0u);
    RODAK_CHECK_EQ(camera_host::requeued_buffers.load(), camera_host::dequeued_buffers.load() + 2u);
    f.Preview();
}

RODAK_TEST("first preview frame allocation failures recover on a later driver buffer") {
    Fixture f;
    camera_host::FailNew(8, 1, 3, AllocationThread::kPreview);
    f.Preview();
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 3u);
    f.camera->StopPreview();
    camera_host::JoinTasks();
    RODAK_CHECK_EQ(camera_host::preview_frame_bytes.load(), 0u);
    RODAK_CHECK_EQ(camera_host::requeued_buffers.load(), camera_host::dequeued_buffers.load() + 2u);
}

RODAK_TEST("snapshot allocation failure releases the lock and preserves caller owned pixels") {
    Fixture f; f.Preview();
    CameraFrame held;
    held.width = held.height = 1;
    held.stride = 2;
    held.rgb565 = {0xab, 0xcd};
    held.sequence = 7;
    const auto sequence = held.sequence;
    const auto pixels = held.rgb565;
    // Continue rejecting allocations while the catch records its short error.
    camera_host::FailNew(SIZE_MAX, 1, SIZE_MAX, AllocationThread::kCaller);
    const bool copied = f.camera->GetLatestFrame(held);
    camera_host::ClearNewFailures();
    RODAK_CHECK_FALSE(copied);
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 1u);
    RODAK_CHECK_EQ(held.sequence, sequence);
    RODAK_CHECK_EQ(held.rgb565, pixels);
    RODAK_CHECK_EQ(f.camera->last_error(), "Camera OOM");
    RODAK_CHECK(f.camera->GetLatestFrame(held));
    f.camera->StopPreview();
}

RODAK_TEST("camera JPEG keeps one compact STL result and heap-caps scratch buffers") {
    Fixture f; f.Preview();
    Bytes jpeg{1, 2, 3};
    camera_host::FailNew(8, 1, 1, AllocationThread::kCaller);
    RODAK_CHECK_FALSE(f.camera->CaptureJpeg(jpeg));
    camera_host::ClearNewFailures();
    RODAK_CHECK(jpeg.empty());
    RODAK_CHECK_EQ(f.camera->last_error(), "Camera OOM");
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 1u);
    RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
    RODAK_CHECK_EQ(camera_host::aligned_buffers.load(), 0u);
    RODAK_CHECK(f.camera->GetState().preview_running);

    camera_host::FailNew(8, 2, 1, AllocationThread::kCaller);
    RODAK_CHECK(f.camera->CaptureJpeg(jpeg));
    camera_host::ClearNewFailures();
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 1u);
    RODAK_CHECK_EQ(jpeg, camera_host::EncodedBytes());

    camera_host::FailNew(96 * 1024, 1, 1, AllocationThread::kCaller);
    RODAK_CHECK(f.camera->CaptureJpeg(jpeg));
    camera_host::ClearNewFailures();
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 1u);
    RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
    RODAK_CHECK_EQ(camera_host::aligned_buffers.load(), 0u);
}

RODAK_TEST("camera JPEG encoder state is opened and closed only inside the PSRAM allocation scope") {
    Fixture f; f.Preview();
    Bytes jpeg;
    RODAK_CHECK(f.camera->CaptureJpeg(jpeg));
    camera_host::fail_encoder_process = true;
    RODAK_CHECK_FALSE(f.camera->CaptureJpeg(jpeg));
    camera_host::fail_encoder_process = false;
    std::atomic<unsigned> delivered{0};
    RODAK_CHECK(f.camera->StartJpegStream(30, [&](Bytes&&, uint32_t, int64_t) { ++delivered; }));
    RODAK_CHECK(WaitFor([&] { return delivered > 0; }));
    f.camera->StopJpegStream();
    RODAK_CHECK_EQ(camera_host::unscoped_encoder_calls.load(), 0u);
    RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
}

RODAK_TEST("camera state and error snapshots keep locks usable during repeated allocation failure") {
    Fixture f; f.Preview(); f.Save();
    camera_host::FailNew(SIZE_MAX, 1, SIZE_MAX, AllocationThread::kCaller);
    auto state = f.camera->GetState();
    camera_host::ClearNewFailures();
    RODAK_CHECK(state.preview_running);
    RODAK_CHECK(state.has_frame);
    RODAK_CHECK(state.last_saved_path.empty());
    RODAK_CHECK_EQ(state.last_error, "Camera OOM");
    f.camera->StopPreview();
    Bytes jpeg;
    RODAK_CHECK_FALSE(f.camera->CaptureJpeg(jpeg));
    camera_host::FailNew(SIZE_MAX, 1, SIZE_MAX, AllocationThread::kCaller);
    auto error = f.camera->last_error();
    camera_host::ClearNewFailures();
    RODAK_CHECK_EQ(error, "Camera OOM");
    f.Preview();
}

RODAK_TEST("camera JPEG worker recovers from callback copy allocation failure without holding its lock") {
    Fixture f; f.Preview();
    std::atomic<unsigned> delivered{0};
    struct Callback {
        std::array<uint8_t, 128> storage{};
        std::atomic<unsigned>* delivered;
        void operator()(Bytes&&, uint32_t, int64_t) const { ++*delivered; }
    };
    camera_host::FailNew(sizeof(Callback), 1, 3, AllocationThread::kJpeg);
    RODAK_CHECK(f.camera->StartJpegStream(30, Callback{{}, &delivered}));
    RODAK_CHECK(WaitFor([&] { return delivered > 0; }));
    f.camera->StopJpegStream();
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 3u);
    RODAK_CHECK_EQ(f.camera->last_error(), "Camera OOM");
    RODAK_CHECK(f.camera->GetState().preview_running);
    RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
    RODAK_CHECK_EQ(camera_host::aligned_buffers.load(), 0u);
}

RODAK_TEST("camera JPEG callback bad_alloc consumes its sequence and permits later frames") {
    Fixture f; f.Preview();
    camera_host::pause_frames = true;
    RODAK_CHECK(WaitFor([] { return camera_host::frames_paused.load(); }));
    std::atomic<unsigned> attempts{0}, delivered{0};
    std::atomic<uint32_t> rejected{0}, accepted{0};
    RODAK_CHECK(f.camera->StartJpegStream(30, [&](Bytes&&, uint32_t sequence, int64_t) {
        if (attempts++ == 0) { rejected = sequence; throw std::bad_alloc(); }
        accepted = sequence;
        ++delivered;
    }));
    RODAK_CHECK(WaitFor([&] { return attempts > 0; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    const auto attempts_before_new_frame = attempts.load();
    camera_host::pause_frames = false;
    RODAK_CHECK(WaitFor([&] { return delivered > 0; }));
    f.camera->StopJpegStream();
    RODAK_CHECK_EQ(attempts_before_new_frame, 1u);
    RODAK_CHECK(accepted > rejected);
    RODAK_CHECK_EQ(f.camera->last_error(), "Camera OOM");
    RODAK_CHECK(f.camera->GetState().preview_running);
    RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
    RODAK_CHECK_EQ(camera_host::aligned_buffers.load(), 0u);
}

RODAK_TEST("camera JPEG stop remains observable during persistent callback copy failure") {
    Fixture f; f.Preview();
    struct Callback {
        std::array<uint8_t, 128> storage{};
        void operator()(Bytes&&, uint32_t, int64_t) const {}
    };
    camera_host::FailNew(sizeof(Callback), 1, SIZE_MAX, AllocationThread::kJpeg);
    RODAK_CHECK(f.camera->StartJpegStream(30, Callback{}));
    RODAK_CHECK(WaitFor([] { return camera_host::new_failures >= 3; }));
    const auto start = std::chrono::steady_clock::now();
    f.camera->StopJpegStream();
    camera_host::ClearNewFailures();
    RODAK_CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
    RODAK_CHECK(f.camera->GetState().preview_running);
}

RODAK_TEST("camera video buffer table allocation failure closes the device and permits retry") {
    Fixture f;
    camera_host::FailNew(2 * (sizeof(void*) + sizeof(size_t)), 1, 1, AllocationThread::kCaller);
    const bool started = f.camera->StartPreview(2, 2);
    camera_host::ClearNewFailures();
    RODAK_CHECK_FALSE(started);
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 1u);
    RODAK_CHECK_EQ(f.camera->last_error(), "Camera OOM");
    RODAK_CHECK_FALSE(f.camera->GetState().preview_running);
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 0u);
    f.Preview();
}

RODAK_TEST("camera STREAMON failure releases unopened stream resources and permits retry") {
    Fixture f;
    camera_host::streamon_result = -1;
    camera_host::streamoff_result = -1;
    RODAK_CHECK_FALSE(f.camera->StartPreview(2, 2));
    RODAK_CHECK_EQ(camera_host::streamon_calls.load(), 1u);
    RODAK_CHECK_EQ(camera_host::streamoff_calls.load(), 0u);
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 0u);
    RODAK_CHECK_FALSE(f.camera->GetState().preview_running);
    RODAK_CHECK(f.camera->last_error().find("Failed to start camera stream") != std::string::npos);

    camera_host::streamon_result = 0;
    camera_host::streamoff_result = 0;
    f.Preview();
    f.camera->StopPreview();
    camera_host::JoinTasks();
    RODAK_CHECK_EQ(camera_host::streamon_calls.load(), 2u);
    RODAK_CHECK_EQ(camera_host::streamoff_calls.load(), 1u);
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 0u);
}

RODAK_TEST("camera successful file write publishes results without allocating afterward") {
    Fixture f; f.Preview();
    camera_host::write_hook = [] {
        camera_host::FailNew(SIZE_MAX, 1, SIZE_MAX, AllocationThread::kCaller);
    };
    std::string path;
    const bool saved = f.camera->CapturePhoto(path);
    camera_host::ClearNewFailures();
    camera_host::write_hook = {};
    RODAK_CHECK(saved);
    RODAK_CHECK_FALSE(path.empty());
    RODAK_CHECK_EQ(f.camera->GetState().last_saved_path, path);
    RODAK_CHECK_EQ(f.Read(path), camera_host::EncodedBytes());
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 0u);
    RODAK_CHECK_FALSE(f.Save().empty());
}

RODAK_TEST("camera save allocation rejection preserves historical result and permits retry") {
    Fixture f; f.Preview();
    const auto previous = f.Save();
    camera_host::FailNew(previous.size() + 1, 1, 1, AllocationThread::kCaller);
    std::string path;
    const bool saved = f.camera->CapturePhoto(path);
    camera_host::ClearNewFailures();
    RODAK_CHECK_FALSE(saved);
    RODAK_CHECK(path.empty());
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 1u);
    RODAK_CHECK_EQ(f.camera->GetState().last_saved_path, previous);
    RODAK_CHECK_EQ(f.PhotoCount(), 1u);
    RODAK_CHECK_EQ(f.Read(previous), camera_host::EncodedBytes());
    RODAK_CHECK_FALSE(f.Save().empty());
}

RODAK_TEST("camera JPEG worker snapshot OOM drops attempts then recovers with resources released") {
    Fixture f; f.Preview();
    std::atomic<unsigned> delivered{0};
    camera_host::FailNew(8, 1, 3, AllocationThread::kJpeg);
    RODAK_CHECK(f.camera->StartJpegStream(30, [&](Bytes&&, uint32_t, int64_t) { ++delivered; }));
    RODAK_CHECK(WaitFor([&] { return delivered > 0; }));
    f.camera->StopJpegStream();
    RODAK_CHECK_EQ(camera_host::new_failures.load(), 3u);
    RODAK_CHECK_EQ(camera_host::encoder_handles.load(), 0u);
    RODAK_CHECK_EQ(camera_host::aligned_buffers.load(), 0u);
    RODAK_CHECK(f.camera->GetState().preview_running);
}

RODAK_TEST("camera WithCaps workers reclaim their buffers without exit allocation or cleanup tasks") {
    Fixture f; f.Preview();
    std::atomic<unsigned> delivered{0};
    RODAK_CHECK(f.camera->StartJpegStream(30, [&](Bytes&&, uint32_t, int64_t) { ++delivered; }));
    RODAK_CHECK(WaitFor([&] { return delivered > 0; }));
    retirement_host::RejectCleanupTask(true);
    const auto before = retirement_host::Snapshot();
    f.camera->StopJpegStream();
    f.camera->StopPreview();
    const auto after = retirement_host::Snapshot();
    RODAK_CHECK_EQ(after.task_deletes - before.task_deletes, 2u);
    RODAK_CHECK_EQ(after.live_tasks, 0u);
    RODAK_CHECK_EQ(after.live_task_buffers, 0u);
    RODAK_CHECK_EQ(after.allocation_calls, before.allocation_calls);
    RODAK_CHECK_EQ(after.cleanup_create_attempts, 0u);
}

RODAK_TEST("camera task creation failures cancel reserved generations and permit retry") {
    Fixture f;
    retirement_host::SetCreationAllowed(false);
    RODAK_CHECK_FALSE(f.camera->StartPreview(2, 2));
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 0u);
    retirement_host::SetCreationAllowed(true);
    f.Preview();
    retirement_host::SetCreationAllowed(false);
    RODAK_CHECK_FALSE(f.camera->StartJpegStream(30, [](Bytes&&, uint32_t, int64_t) {}));
    RODAK_CHECK(f.camera->GetState().preview_running);
    retirement_host::SetCreationAllowed(true);
    RODAK_CHECK(f.camera->StartJpegStream(30, [](Bytes&&, uint32_t, int64_t) {}));
    f.camera->StopJpegStream();
    f.camera->StopPreview();
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
}

namespace {
std::atomic<unsigned> publication_hook_calls{0};
std::atomic<bool> preview_entered_before_publication{false};
void ObservePreviewPublication(TaskHandle_t) {
    ++publication_hook_calls;
    preview_entered_before_publication = camera_host::dequeued_buffers != 0;
}
}

RODAK_TEST("camera preview scheduled inside real WithCaps creation waits for handle publication") {
    Fixture f;
    publication_hook_calls = 0;
    preview_entered_before_publication = false;
    retirement_host::SetBeforeCreateReturnsHook(ObservePreviewPublication);
    f.Preview();
    retirement_host::SetBeforeCreateReturnsHook(nullptr);
    f.camera->StopPreview();
    RODAK_CHECK_EQ(publication_hook_calls.load(), 1u);
    RODAK_CHECK_FALSE(preview_entered_before_publication.load());
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
}

RODAK_TEST("concurrent camera JPEG Stop callers wait for one generation and reclaim once") {
    Fixture f; f.Preview();
    retirement_host::Gate callback;
    RODAK_CHECK(f.camera->StartJpegStream(30, [&](Bytes&&, uint32_t, int64_t) {
        callback.Enter();
    }));
    const bool entered = callback.Wait();
    auto first = std::async(std::launch::async, [&] { f.camera->StopJpegStream(); });
    auto second = std::async(std::launch::async, [&] { f.camera->StopJpegStream(); });
    const bool first_waited = first.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout;
    const bool second_waited = second.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout;
    callback.Release();
    first.get();
    second.get();
    RODAK_CHECK(entered);
    RODAK_CHECK(first_waited);
    RODAK_CHECK(second_waited);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 1u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_tasks, 1u);
}

RODAK_TEST("camera JPEG callback self Stop returns and permanent owner pump reclaims autonomously") {
    Fixture f; f.Preview();
    std::atomic<bool> returned{false};
    const auto before = retirement_host::Snapshot();
    RODAK_CHECK(f.camera->StartJpegStream(30, [&](Bytes&&, uint32_t, int64_t) {
        f.camera->StopJpegStream();
        returned = true;
    }));
    RODAK_CHECK(WaitFor([&] { return returned.load(); }));
    // No external Stop/Start/Join is used to make autonomous retirement happen.
    RODAK_CHECK(WaitFor([&] {
        PumpTaskRetirements();
        return retirement_host::Snapshot().task_deletes == before.task_deletes + 1;
    }));
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_tasks, 1u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().cleanup_create_attempts, 0u);
}

RODAK_TEST("camera autonomous preview failure is reclaimed by the permanent owner pump") {
    Fixture f; f.Preview();
    camera_host::fail_dequeue = true;
    RODAK_CHECK(WaitFor([&] { return !f.camera->GetState().preview_running; }));
    RODAK_CHECK(WaitFor([] {
        PumpTaskRetirements();
        return retirement_host::Snapshot().live_tasks == 0;
    }));
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
    RODAK_CHECK_EQ(camera_host::frame_mappings.load(), 0u);
}

RODAK_TEST("camera JPEG callback destruction can start a replacement without extending old Stop") {
    Fixture f; f.Preview();
    retirement_host::Gate old_callback, replacement_callback;
    std::atomic<bool> replaced{false};
    struct Restart {
        CameraService* service;
        retirement_host::Gate* replacement;
        std::atomic<bool>* replaced;
        ~Restart() {
            *replaced = service->StartJpegStream(30, [gate = replacement](Bytes&&, uint32_t, int64_t) {
                gate->Enter();
            });
        }
    };
    auto capture = std::make_shared<Restart>();
    capture->service = f.camera.get();
    capture->replacement = &replacement_callback;
    capture->replaced = &replaced;
    RODAK_CHECK(f.camera->StartJpegStream(30, [capture, &old_callback](Bytes&&, uint32_t, int64_t) {
        old_callback.Enter();
    }));
    capture.reset();
    const bool entered = old_callback.Wait();
    auto old_stop = std::async(std::launch::async, [&] { f.camera->StopJpegStream(); });
    const bool waited = old_stop.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout;
    old_callback.Release();
    const bool replacement_entered = replacement_callback.Wait();
    const bool old_completed = old_stop.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    replacement_callback.Release();
    old_stop.get();
    f.camera->StopJpegStream();
    RODAK_CHECK(entered);
    RODAK_CHECK(waited);
    RODAK_CHECK(replaced.load());
    RODAK_CHECK(replacement_entered);
    RODAK_CHECK(old_completed);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 2u);
}

RODAK_TEST("camera late JPEG Stop still waits for the final callback capture destructor") {
    Fixture f; f.Preview();
    retirement_host::Gate destructor;
    struct Capture {
        retirement_host::Gate* gate;
        ~Capture() { gate->Enter(); }
    };
    auto capture = std::make_shared<Capture>();
    capture->gate = &destructor;
    std::atomic<bool> delivered{false};
    RODAK_CHECK(f.camera->StartJpegStream(30, [capture, &delivered](Bytes&&, uint32_t, int64_t) {
        delivered = true;
    }));
    capture.reset();
    RODAK_CHECK(WaitFor([&] { return delivered.load(); }));
    auto first = std::async(std::launch::async, [&] { f.camera->StopJpegStream(); });
    const bool destructor_entered = destructor.Wait();
    // Logical completion is already visible here. The retained most recent
    // ticket must still join the old worker's unfinished local destructor.
    auto late = std::async(std::launch::async, [&] { f.camera->StopJpegStream(); });
    const bool first_waited = first.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout;
    const bool late_waited = late.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout;
    const auto before_release = retirement_host::Snapshot().task_deletes;
    destructor.Release();
    first.get();
    late.get();
    RODAK_CHECK(destructor_entered);
    RODAK_CHECK(first_waited);
    RODAK_CHECK(late_waited);
    RODAK_CHECK_EQ(before_release, 0u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 1u);
}

RODAK_TEST("camera preview self Stop can reenter while an external Stop joins the same worker") {
    Fixture f; f.Preview();
    std::atomic<bool> self_stop_returned{false};
    camera_host::preview_state_query_hook = [&] {
        f.camera->StopPreview();
        self_stop_returned = true;
    };
    f.camera->StopPreview();
    camera_host::preview_state_query_hook = {};
    RODAK_CHECK(self_stop_returned.load());
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
}

RODAK_TEST("camera destruction closes admission before releasing callback captures") {
    Fixture f; f.Preview();
    std::atomic<bool> rejected{false}, preview_rejected{false};
    struct Restart {
        CameraService* service;
        std::atomic<bool>* rejected;
        std::atomic<bool>* preview_rejected;
        ~Restart() {
            *rejected = !service->StartJpegStream(30, [](Bytes&&, uint32_t, int64_t) {});
            // The old preview still runs here and already owns this lease;
            // Close must reject even the otherwise successful fast path.
            *preview_rejected = !service->StartPreview(2, 2);
        }
    };
    auto capture = std::make_shared<Restart>();
    capture->service = f.camera.get();
    capture->rejected = &rejected;
    capture->preview_rejected = &preview_rejected;
    RODAK_CHECK(f.camera->StartJpegStream(30, [capture](Bytes&&, uint32_t, int64_t) {}));
    capture.reset();
    f.camera.reset();
    RODAK_CHECK(rejected.load());
    RODAK_CHECK(preview_rejected.load());
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_tasks, 0u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
}

RODAK_TEST("failed camera replacement creation preserves the unfinished previous generation for late Stop") {
    Fixture f; f.Preview();
    retirement_host::Gate destructor;
    std::atomic<bool> rejected{false};
    struct Capture {
        CameraService* service;
        retirement_host::Gate* gate;
        std::atomic<bool>* rejected;
        ~Capture() {
            retirement_host::SetCreationAllowed(false);
            *rejected = !service->StartJpegStream(30, [](Bytes&&, uint32_t, int64_t) {});
            retirement_host::SetCreationAllowed(true);
            gate->Enter();
        }
    };
    auto capture = std::make_shared<Capture>();
    capture->service = f.camera.get();
    capture->gate = &destructor;
    capture->rejected = &rejected;
    RODAK_CHECK(f.camera->StartJpegStream(30, [capture](Bytes&&, uint32_t, int64_t) {}));
    capture.reset();
    auto first = std::async(std::launch::async, [&] { f.camera->StopJpegStream(); });
    const bool entered = destructor.Wait();
    auto late = std::async(std::launch::async, [&] { f.camera->StopJpegStream(); });
    const bool waited = late.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout;
    destructor.Release();
    first.get();
    late.get();
    RODAK_CHECK(entered);
    RODAK_CHECK(rejected.load());
    RODAK_CHECK(waited);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 1u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 2u);
}

RODAK_TEST("failed preview replacement preserves the old task until real IDF core convergence") {
    Fixture f; f.Preview();
    retirement_host::Gate old_core;
    retirement_host::HoldCoreAfterSuspend(&old_core);
    camera_host::fail_dequeue = true;
    const bool exited_body = old_core.Wait();
    camera_host::fail_dequeue = false;
    retirement_host::SetCreationAllowed(false);
    const bool rejected = !f.camera->StartPreview(2, 2);
    retirement_host::SetCreationAllowed(true);
    auto late = std::async(std::launch::async, [&] { f.camera->StopPreview(); });
    const bool waited = late.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout;
    const auto deleted_before_convergence = retirement_host::Snapshot().task_deletes;
    old_core.Release();
    late.get();
    retirement_host::HoldCoreAfterSuspend(nullptr);
    RODAK_CHECK(exited_body);
    RODAK_CHECK(rejected);
    RODAK_CHECK(waited);
    RODAK_CHECK_EQ(deleted_before_convergence, 0u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 1u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
}

RODAK_TEST("camera writes mirror off into the sensor mode register and applies a new orientation on the next stream") {
    Fixture f;
    // The driver's 320x240 table leaves CISCTL_MODE1 (page 0, 0x14) at 0x11: mirror on.
    camera_host::sensor_registers[0][0x14] = 0x11;
    RODAK_CHECK_FALSE(f.camera->horizontal_mirror());
    RODAK_CHECK_FALSE(f.camera->vertical_flip());
    f.Preview();
    RODAK_CHECK_EQ(static_cast<int>(camera_host::sensor_registers[0][0x14]), 0x10);
    f.camera->StopPreview();
    camera_host::JoinTasks();

    f.camera->SetOrientation(true, true);
    f.Preview();
    RODAK_CHECK_EQ(static_cast<int>(camera_host::sensor_registers[0][0x14]), 0x13);
    f.camera->StopPreview();
    camera_host::JoinTasks();
}
