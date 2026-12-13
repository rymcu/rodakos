#pragma once

#include "phone_os/mqtt_command_ledger.h"
#include "phone_os/mqtt_stream_peer.h"
#include "phone_os/stream_lease.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

struct cJSON;

namespace rodakos {

// The connection a command arrived on; its output may only leave on that same connection.
struct MqttCommandContext {
    uint32_t client_generation = 0;
    uint64_t connection_epoch = 0;
    std::string ack_topic;
};

// What the stream side needs from the MQTT transport. The transport owns the client, its
// generation, the connection epoch and the effect authority; the stream side only reads them.
class MqttStreamTransport {
public:
    // The next three are called with the MQTT state lock held.
    virtual bool IsCommandContextCurrentLocked(const MqttCommandContext& context) const = 0;
    virtual bool IsEffectAuthorityActiveLocked() const = 0;
    // The started, connected, authorized client of exactly this generation and epoch.
    virtual bool IsStreamScopeCurrentLocked(uint32_t client_generation,
                                            uint64_t connection_epoch) const = 0;
    // Takes the client API lock and then the MQTT state lock, so it is never called with the
    // state lock held. Drops the output unless the context and the lease are still current.
    virtual bool QueueStreamPublication(const MqttCommandContext& context, const std::string& payload,
                                        const StreamLeasePtr& lease, bool terminal, bool display) = 0;

protected:
    ~MqttStreamTransport() = default;
};

// Camera and display stream control over MQTT: the stream leases and their closed-stream
// proofs, the camera/display.stream.* commands, peer signaling and state output, the display
// remote-control gate and the PC status sideband.
//
// Lock order, outermost first. Each edge is only ever taken in this direction:
//   lifecycle_mutex_ (recursive) -> stream operation -> mqtt_mutex_
//   lifecycle_mutex_ (recursive) -> client_api_mutex_ -> mqtt_mutex_
//   stream operation -> client_api_mutex_ -> mqtt_mutex_   (peer output while a peer starts,
//                                                          signals or joins its callbacks)
// lifecycle_mutex_ is recursive only because Start rolls back through Stop on the same thread
// when the network listener cannot register. Stop drops mqtt_mutex_ after detaching the client,
// waits here for any running Start or Stop, and only after that takes client_api_mutex_ to
// destroy the client. Credential refresh likewise drops client_api_mutex_ and mqtt_mutex_
// before it waits here. ESP-MQTT and peer callbacks take only mqtt_mutex_ and never the stream
// operation lock: they revoke a lease and leave its teardown to the next holder, so a native
// Stop that joins a peer callback never waits on them. Native peer Start, Stop and signal calls
// run with the stream operation lock held and mqtt_mutex_ released, and no user callback runs
// under mqtt_mutex_.
class MqttStreamHandler {
public:
    using DisplayControlReply = MqttDisplayStreamControlReply;
    using DisplayControlCallback = std::function<void(const StreamLeasePtr& lease,
        const std::string& payload, DisplayControlReply reply)>;

    struct ControlGateTiming {
        uint64_t callback_no = 0;
        uint64_t instance_nonce = 0;
        int64_t started_us = 0;
        int64_t acquired_us = 0;
        int64_t checked_us = 0;
        bool current = false;
    };

    // The literal stream fields of one command. Other commands carry stream == false.
    struct Request {
        bool stream = false;
        bool display = false;
        bool exact_stop = false;
        std::string stop_start_command;
        std::string session_id;
    };

    // state_mutex is the service's MQTT state lock; it guards every lease field here, so no
    // lock is added to the order.
    MqttStreamHandler(MqttStreamTransport& transport, std::mutex& state_mutex)
        : transport_(transport), state_mutex_(state_mutex) {}
    MqttStreamHandler(const MqttStreamHandler&) = delete;
    MqttStreamHandler& operator=(const MqttStreamHandler&) = delete;

    // Set before Start(); command and cleanup paths read the bindings without a lock. Defined
    // only when rodakos_cloud is built with stream peers, so a build without them fails to link
    // a peer injection instead of answering as if no peer had been bound.
    void SetCameraPeer(MqttCameraStreamPeerBinding peer);
    void SetDisplayPeer(MqttDisplayStreamPeerBinding peer);
    void SetDisplayControlCallback(DisplayControlCallback callback);

    static Request ParseRequest(const std::string& command, const cJSON* request);
    static void HandlePcStatus(const std::string& payload);

    // A stream command holds the returned operation lock from before its ledger admission until
    // its result is final, after first finishing any peer an earlier revocation left running.
    // Other commands get an unlocked guard.
    std::unique_lock<std::mutex> BeginCommand(const Request& request);
    // A cached exact Stop success replays only for the same closed instance on the same
    // connection; otherwise it becomes not found. Takes the MQTT state lock.
    void ScopeExactStopReplay(const Request& request, const MqttCommandContext& context,
                              const MqttCommandLedger::CompletionScope& scope,
                              std::string& acknowledgement);
    // Runs one admitted stream command with the operation lock from BeginCommand held, and
    // finishes any peer revoked meanwhile before returning.
    bool Execute(const Request& request, const std::string& command, const std::string& command_no,
                 const std::string& payload, const cJSON* json, const MqttCommandContext& context,
                 cJSON* result, std::string& error_code,
                 MqttCommandLedger::CompletionScope& completion_scope);

    void StopStream(bool display);
    // Finishes revoked peers when a revocation is pending. Never called with the MQTT state or
    // SDK API lock held.
    void CleanupRevokedStreams();

    // The remaining calls run with the MQTT state lock held.
    bool IsStreamPublicationCurrentLocked(const StreamLeasePtr& lease, bool terminal,
                                          bool display) const;
    void OnConnectionEpochAdvancedLocked();
    void ForgetClosedStreamsLocked();
    bool TakeControlGateTimingLocked(ControlGateTiming& timing);

private:
    using PeerCommand = bool (MqttStreamHandler::*)(
        const Request& request, const std::string& command, const std::string& command_no,
        const std::string& payload, const cJSON* json, const MqttCommandContext& context,
        cJSON* result, std::string& error_code,
        MqttCommandLedger::CompletionScope& completion_scope);

    // The rest of an admitted command once its scope is current and its peer is bound. Defined
    // with the peer setters, which are its only binders, so this file never links it.
    bool ExecutePeerCommand(const Request& request, const std::string& command,
                            const std::string& command_no, const std::string& payload,
                            const cJSON* json, const MqttCommandContext& context, cJSON* result,
                            std::string& error_code,
                            MqttCommandLedger::CompletionScope& completion_scope);
    void RevokeStreamLease(const StreamLeasePtr& lease);
    StreamLeasePtr FindClosedStreamLocked(bool display, const std::string& session_id,
                                          const std::string& start_command_no) const;
    void CleanupRevokedStreamsLocked();

    MqttStreamTransport& transport_;
    std::mutex& state_mutex_;
    MqttCameraStreamPeerBinding camera_peer_;
    MqttDisplayStreamPeerBinding display_peer_;
    DisplayControlCallback display_control_callback_;
    // Written with the bindings before Start(), and read the same way.
    PeerCommand peer_command_ = nullptr;
    // Only command/worker callers enter this lock. SDK and peer callbacks
    // revoke leases under the MQTT state lock without waiting for resource teardown.
    std::mutex stream_operation_mutex_;
    StreamLeasePtr camera_lease_;
    StreamLeasePtr display_lease_;
    StreamLeasePtr camera_closed_lease_;
    StreamLeasePtr display_closed_lease_;
    uint64_t next_stream_instance_nonce_ = 0;
    uint64_t camera_latest_nonce_ = 0;
    uint64_t display_latest_nonce_ = 0;
    bool stream_cleanup_pending_ = false;
    ControlGateTiming control_gate_timing_{};
    bool control_gate_timing_pending_ = false;
    int64_t control_gate_next_log_us_ = 0;
};

}  // namespace rodakos
