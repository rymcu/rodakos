#include "test_framework.h"
#include "host_runtime.h"
#include "sdk_runtime.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/realtime_voice_transport.h"
#include "phone_os/voice_prepare_priority_observer.h"
#include <cJSON.h>
#include <cstdlib>
#include <cstring>
#include <new>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Tracks live heap blocks of at least 32 KiB, enough to see a partial inbound message buffer.
namespace large_blocks {
constexpr size_t kThreshold=32*1024;
std::mutex lock;
void* slots[16]={};
// Injected exhaustion: refuse the next block of one exact size, or every block of at least
// kThreshold bytes.
std::atomic<size_t> reject_exact{0};
std::atomic<bool> reject_large{false};
std::atomic<unsigned> rejected{0};
// The largest block of at least kThreshold bytes requested since the last reset.
std::atomic<size_t> largest{0};
unsigned Live() {
    std::lock_guard<std::mutex> guard(lock); unsigned count=0;
    for(void* slot:slots) count+=slot!=nullptr;
    return count;
}
void* Allocate(size_t size) noexcept {
    if(size>=kThreshold) {
        size_t seen=largest.load();
        while(size>seen && !largest.compare_exchange_weak(seen,size)) {}
    }
    size_t exact=size;
    if((size!=0 && reject_exact.compare_exchange_strong(exact,0)) || (reject_large.load() && size>=kThreshold)) {
        rejected.fetch_add(1);
        return nullptr;
    }
    void* value=std::malloc(size==0 ? 1 : size);
    if(value!=nullptr && size>=kThreshold) {
        std::lock_guard<std::mutex> guard(lock);
        for(void*& slot:slots) if(slot==nullptr) { slot=value; break; }
    }
    return value;
}
void Release(void* value) noexcept {
    if(value==nullptr) return;
    {
        std::lock_guard<std::mutex> guard(lock);
        for(void*& slot:slots) if(slot==value) { slot=nullptr; break; }
    }
    std::free(value);
}
}
// Every non-aligned form is replaced so that no block crosses the sanitizer's own allocator.
void* operator new(size_t size) { if(void* value=large_blocks::Allocate(size)) return value; throw std::bad_alloc(); }
void* operator new[](size_t size) { if(void* value=large_blocks::Allocate(size)) return value; throw std::bad_alloc(); }
void* operator new(size_t size,const std::nothrow_t&) noexcept { return large_blocks::Allocate(size); }
void* operator new[](size_t size,const std::nothrow_t&) noexcept { return large_blocks::Allocate(size); }
void operator delete(void* value) noexcept { large_blocks::Release(value); }
void operator delete[](void* value) noexcept { large_blocks::Release(value); }
void operator delete(void* value,size_t) noexcept { large_blocks::Release(value); }
void operator delete[](void* value,size_t) noexcept { large_blocks::Release(value); }
void operator delete(void* value,const std::nothrow_t&) noexcept { large_blocks::Release(value); }
void operator delete[](void* value,const std::nothrow_t&) noexcept { large_blocks::Release(value); }

// cJSON_Parse records failures in a process-wide static. The concurrent reconnect test feeds the
// transport from two host threads, which the device never does, so serialize it here only.
extern "C" cJSON* __real_cJSON_Parse(const char* value);
extern "C" cJSON* __wrap_cJSON_Parse(const char* value) {
    static std::mutex lock;
    std::lock_guard<std::mutex> guard(lock);
    return __real_cJSON_Parse(value);
}

using rodakos::VoicePreparePriorityStage;
namespace {
using Stage = VoicePreparePriorityStage;
void RespondVoice() {
    trust_test::RespondBound();
    const auto token_url=rodakos::ServerTrustUrlOrigin(trust_test::BootstrapUrl())+"/api/v1/aiot/devices/auth/token";
    auto* root=cJSON_Parse(trust_test::replies[token_url].body.c_str());
    auto* voice=cJSON_Parse(R"({"schema":"rodak-realtime-voice/v1","protocol":"rodak-realtime-voice",
        "protocolVersion":1,"transport":"websocket","authMode":"device-token",
        "uplink":{"codec":"opus","sampleRateHz":16000,"channels":1,"frameDurationMs":60},
        "downlink":{"codec":"opus","sampleRateHz":24000,"channels":1,"frameDurationMs":60},
        "limits":{"maxAudioFrameBytes":8192,"maxControlBytes":65536},"features":[],
        "capabilities":["session","audio-input","audio-output"],
        "events":["session.open","session.ready","input.start","input.stop","wake.detected",
                  "playback.abort","vad","output.start","output.stop","session.end","mcp","error"]})");
    const auto endpoint="wss://"+trust_test::TestTrust().tls_name+":9443/voice";
    cJSON_AddStringToObject(voice,"endpoint",endpoint.c_str());
    cJSON_AddItemToObject(cJSON_GetObjectItem(root,"data"),"realtimeVoice",voice);
    char* text=cJSON_PrintUnformatted(root);
    trust_test::replies[token_url].body=text;
    cJSON_free(text);cJSON_Delete(root);
}
struct Fixture {
    rodakos::DeviceCloudConfigService cloud;
    std::unique_ptr<rodakos::RodakRealtimeVoiceTransport> transport;
    explicit Fixture(unsigned fail_creation=0,bool configured=true,bool voice=true) {
        prepare_host::Reset(fail_creation);trust_test::Reset();
        rodakos::VoicePreparePrioritySnapshot stale{};
        while(rodakos::TryTakeCompletedVoicePreparePrioritySnapshot(stale)) {}
        if(configured) {
            trust_test::SeedBoundLegacy();
            const auto trust=trust_test::TestTrust();std::string proof;
            RODAK_CHECK_EQ(cloud.SaveSerialProvisioning(trust_test::BootstrapUrl(),std::string(64,'a'),proof,&trust),rodakos::ProvisioningUrlSaveResult::kSaved);
            if(voice) RespondVoice(); else trust_test::RespondBound();
            rodakos::DeviceCloudConfig config;
            RODAK_CHECK(cloud.Refresh(config));
            RODAK_CHECK_EQ(config.has_realtime_voice_config,voice);
        }
        transport=std::make_unique<rodakos::RodakRealtimeVoiceTransport>(cloud);
        trust_test::requests.clear();prepare_host::ClearTrace();
    }
    ~Fixture() { prepare_host::after_cloud_return={}; }
};
void CheckSnapshot(std::initializer_list<Stage> stages,std::initializer_list<bool> holds,unsigned calls) {
    rodakos::VoicePreparePrioritySnapshot value{};
    RODAK_CHECK(rodakos::TryTakeCompletedVoicePreparePrioritySnapshot(value));
    RODAK_CHECK_EQ(value.count,stages.size());
    RODAK_CHECK_FALSE(prepare_host::PriorityOpenStates().back());
    unsigned i=0;
    for(auto stage:stages) {
        RODAK_CHECK_EQ(value.samples[i].stage,stage);
        RODAK_CHECK_EQ(value.samples[i].effective_priority,4U);
        RODAK_CHECK_EQ(value.samples[i].self_handle,value.self_handle);
        RODAK_CHECK(value.samples[i].after_us>=value.samples[i].before_us);
        const unsigned expected_returns=(stage==Stage::kCloudReturned || stage==Stage::kOpenReleased) ? calls : 0;
        RODAK_CHECK_EQ(prepare_host::CloudReturnsAtPriorityReads()[i],expected_returns);++i;
    }
    RODAK_CHECK_EQ(value.flags,0U);
    RODAK_CHECK_EQ(prepare_host::PriorityOpenStates(),std::vector<bool>(holds));
    RODAK_CHECK_EQ(prepare_host::CloudCalls(),calls);
    RODAK_CHECK_FALSE(prepare_host::OpenHeld());
    RODAK_CHECK_FALSE(rodakos::TryTakeCompletedVoicePreparePrioritySnapshot(value));
}
void CheckCloudReturn() {
    CheckSnapshot({Stage::kPrepareBegin,Stage::kOpenAcquired,Stage::kCloudReturned,Stage::kOpenReleased},
                  {false,true,true,false},1);
}
}

RODAK_TEST("Start failure closes observation without open mutex or Cloud call") {
    Fixture f(3);
    RODAK_CHECK_FALSE(f.transport->PrepareInteraction());
    CheckSnapshot({Stage::kPrepareBegin,Stage::kExitNoOpen},{false,false},0);
}
RODAK_TEST("Failed open take closes no-open observation without Cloud call") {
    Fixture f;prepare_host::FailOpenTakeOnce();
    RODAK_CHECK_FALSE(f.transport->PrepareInteraction());
    CheckSnapshot({Stage::kPrepareBegin,Stage::kExitNoOpen},{false,false},0);
}
RODAK_TEST("Cancellation after open acquisition observes released mutex at End") {
    Fixture f;
    RODAK_CHECK_FALSE(f.transport->PrepareInteraction([] {return false;}));
    CheckSnapshot({Stage::kPrepareBegin,Stage::kOpenAcquired,Stage::kOpenReleased},{false,true,false},0);
}
RODAK_TEST("Cancellation after closed-channel cleanup still releases before End") {
    Fixture f;unsigned checks=0;
    RODAK_CHECK_FALSE(f.transport->PrepareInteraction([&] {return ++checks<2;}));
    CheckSnapshot({Stage::kPrepareBegin,Stage::kOpenAcquired,Stage::kOpenReleased},{false,true,false},0);
}
RODAK_TEST("Fresh Cloud preparation is called exactly once and repeated scopes drain independently") {
    Fixture f;
    for(unsigned i=0;i<2;++i) {
        prepare_host::ClearTrace();
        RODAK_CHECK(f.transport->PrepareInteraction());CheckCloudReturn();
        RODAK_CHECK(trust_test::requests.empty());
    }
}
RODAK_TEST("Unconfigured real Cloud failure retains cloud-returned and unlocked End") {
    Fixture f(0,false);
    RODAK_CHECK_FALSE(f.transport->PrepareInteraction());CheckCloudReturn();
    RODAK_CHECK(trust_test::requests.empty());
}
RODAK_TEST("Real Cloud TLS-open failure runs one preparation and unlocked End") {
    Fixture f;f.cloud.InvalidateAccessTokenFreshness("new-token");
    trust_test::replies[trust_test::BootstrapUrl()].tls_ok=false;
    RODAK_CHECK_FALSE(f.transport->PrepareInteraction());CheckCloudReturn();
    RODAK_CHECK_EQ(trust_test::requests.size(),1U);
}
RODAK_TEST("Cloud success without voice configuration still observes released mutex") {
    Fixture f(0,true,false);
    RODAK_CHECK_FALSE(f.transport->PrepareInteraction());CheckCloudReturn();
}
RODAK_TEST("Cancellation after actual Cloud return does not repeat preparation") {
    Fixture f;bool allowed=true;
    prepare_host::after_cloud_return=[&] {allowed=false;};
    RODAK_CHECK_FALSE(f.transport->PrepareInteraction([&] {return allowed;}));CheckCloudReturn();
    RODAK_CHECK(trust_test::requests.empty());
}

namespace {
using rodakos::VoiceInboundEvent;
using rodakos::VoiceInboundEventType;
constexpr int kText=1, kBinary=2, kCont=0, kPing=9;
constexpr size_t k64KiB=64*1024;
struct Recorder {
    std::mutex lock;
    std::vector<VoiceInboundEvent> events;
    void Attach(rodakos::RodakRealtimeVoiceTransport& transport) {
        transport.SetInboundHandler([this](VoiceInboundEvent&& event) {
            std::lock_guard<std::mutex> guard(lock); events.push_back(std::move(event));
        });
    }
    size_t Count(VoiceInboundEventType type, uint32_t generation=0) {
        std::lock_guard<std::mutex> guard(lock); size_t count=0;
        for(const auto& event:events) {
            if(event.type==type && (generation==0 || event.transport_generation==generation)) ++count;
        }
        return count;
    }
    VoiceInboundEvent Last() { std::lock_guard<std::mutex> guard(lock); return events.back(); }
};
struct SocketFixture : Fixture {
    Recorder recorder;
    explicit SocketFixture(prepare_host::SocketOptions options={}) {
        prepare_host::EnableSocket(options); recorder.Attach(*transport);
    }
    bool Open() { return transport->PrepareInteraction() && transport->OpenAudioChannel(); }
};
RODAK_TEST("real transport reports credential path before WSS and session ready") {
    using Observer = rodakos::VoiceStartupObserver;
    using Path = rodakos::VoiceCredentialPath;
    for (auto path : {Path::kCached, Path::kRefreshed}) {
        SocketFixture f;
        if (path == Path::kRefreshed) f.cloud.InvalidateAccessTokenFreshness("new-token");
        struct Trace {
            std::vector<Observer::Stage> stages;
            Path path = Path::kUnknown;
            uint32_t connection = 0;
        } trace;
        Observer observer{&trace, 17, [](void* context, uint32_t interaction, Observer::Stage stage,
                                         uint32_t connection, Path source) {
            auto& t = *static_cast<Trace*>(context);
            RODAK_CHECK_EQ(interaction, 17U);
            t.stages.push_back(stage);
            if (stage == Observer::Stage::kCredentialReady) t.path = source;
            if (stage == Observer::Stage::kTransportConnected) t.connection = connection;
            if (stage == Observer::Stage::kSessionReady) RODAK_CHECK_EQ(connection, t.connection);
        }};
        RODAK_CHECK(f.transport->PrepareInteraction({}, observer));
        RODAK_CHECK(f.transport->OpenAudioChannel({}, observer));
        RODAK_CHECK_EQ(trace.path, path);
        RODAK_CHECK_EQ(trace.connection, f.transport->connection_generation());
        const std::vector<Observer::Stage> expected = {Observer::Stage::kCredentialReady,
            Observer::Stage::kTransportConnected, Observer::Stage::kSessionReady};
        RODAK_CHECK_EQ(trace.stages, expected);
    }
}
std::vector<uint8_t> Text(const std::string& text) { return {text.begin(),text.end()}; }
std::string Session() { return "session-"+std::to_string(prepare_host::SessionGeneration()); }
// Valid control JSON padded with trailing whitespace to exactly |size| bytes.
std::vector<uint8_t> Padded(const std::string& json,size_t size) {
    auto value=Text(json); value.resize(size,' '); return value;
}
std::vector<uint8_t> Rav1(uint32_t sequence,size_t payload) {
    std::vector<uint8_t> value(12+payload,0x5a);
    std::memcpy(value.data(),"RAV1",4);
    for(int i=0;i<4;++i) {
        value[4+i]=static_cast<uint8_t>(sequence>>(24-8*i));
        value[8+i]=static_cast<uint8_t>(payload>>(24-8*i));
    }
    return value;
}
void StartOutput(SocketFixture& f,uint32_t epoch) {
    prepare_host::DeliverFrame(prepare_host::CurrentClient(),kText,true,
        Text(R"({"event":"output.start","sessionId":")"+Session()+R"(","playbackEpoch":)"+std::to_string(epoch)+"}"));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kSpeakingStarted),static_cast<size_t>(epoch));
}
}

RODAK_TEST("Real transport opens when session.ready arrives as several SDK chunks") {
    SocketFixture f({.ready_chunk=64,.ready_fragmented=false});
    RODAK_CHECK(f.Open());
    RODAK_CHECK(f.transport->IsAudioChannelOpen());
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError),0U);
    RODAK_CHECK_EQ(prepare_host::LiveClients(),1U);
}

RODAK_TEST("Real transport assembles session.ready across continuation with an interleaved ping") {
    SocketFixture f({.ready_chunk=50,.ready_fragmented=true});
    RODAK_CHECK(f.Open());
    RODAK_CHECK(f.transport->IsAudioChannelOpen());
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError),0U);
}

RODAK_TEST("Real transport delivers exactly 64 KiB of control text and silently drops one byte more") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    void* client=prepare_host::CurrentClient();
    const std::string accepted=R"({"event":"turn.accepted","sessionId":")"+Session()+R"(","turnId":)";
    prepare_host::DeliverFrame(client,kText,true,Padded(accepted+"1}",k64KiB+1),4096);
    RODAK_CHECK_EQ(f.recorder.events.size(),0U);
    prepare_host::DeliverFrame(client,kText,false,Padded(accepted+"2}",k64KiB/2),4096);
    prepare_host::DeliverFrame(client,kCont,true,std::vector<uint8_t>(k64KiB/2+1,' '),4096);
    RODAK_CHECK_EQ(f.recorder.events.size(),0U);
    prepare_host::DeliverFrame(client,kText,false,Padded(accepted+"3}",k64KiB/2),4096);
    prepare_host::DeliverFrame(client,kCont,true,std::vector<uint8_t>(k64KiB/2,' '),4096);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kTurnAccepted),1U);
    RODAK_CHECK_EQ(f.recorder.events.size(),1U);
}

RODAK_TEST("Real transport passes 64 KiB audio to the RAV1 limit and drops one byte more unparsed") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    StartOutput(f,1);
    void* client=prepare_host::CurrentClient();
    prepare_host::DeliverFrame(client,kBinary,true,Rav1(1,k64KiB+1-12),4096);
    RODAK_CHECK_EQ(f.recorder.events.size(),1U);
    const auto audio=Rav1(1,8192);
    prepare_host::DeliverFrame(client,kBinary,false,{audio.begin(),audio.begin()+5000},4096);
    prepare_host::DeliverFrame(client,kPing,true,Text("ping"));
    prepare_host::DeliverFrame(client,kCont,true,{audio.begin()+5000,audio.end()},4096);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kAudio),1U);
    const auto event=f.recorder.Last();
    RODAK_CHECK_EQ(event.audio_sequence,1U);
    RODAK_CHECK_EQ(event.audio.payload.size(),8192U);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError),0U);
    // 64 KiB passes the assembler intact; the negotiated 8 KiB RAV1 limit then rejects it.
    prepare_host::DeliverFrame(client,kBinary,true,Rav1(2,k64KiB-12),4096);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError),1U);
}

RODAK_TEST("Real transport disconnect and reconnect discard a partial message without splicing") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    void* first=prepare_host::CurrentClient();
    const uint32_t first_generation=f.transport->connection_generation();
    prepare_host::DeliverFrame(first,kText,false,Text(R"({"event":"turn.accepted",)"),8);
    prepare_host::Disconnect(first);
    // The client object survives a disconnect; its tail must not complete the discarded head.
    prepare_host::DeliverFrame(first,kCont,true,Text(R"("sessionId":")"+Session()+R"(","turnId":1})"));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kTurnAccepted),0U);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError,first_generation),1U);

    RODAK_CHECK(f.transport->OpenAudioChannel());
    void* second=prepare_host::CurrentClient();
    RODAK_CHECK(second!=first);
    RODAK_CHECK_EQ(prepare_host::LiveClients(),1U);
    prepare_host::DeliverFrame(second,kText,false,Text(R"({"event":"turn.accepted",)"),8);
    RODAK_CHECK(f.transport->OpenAudioChannel());
    void* third=prepare_host::CurrentClient();
    const uint32_t third_generation=f.transport->connection_generation();
    prepare_host::DeliverFrame(third,kCont,true,Text(R"("sessionId":")"+Session()+R"(","turnId":1})"));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kTurnAccepted),0U);
    prepare_host::DeliverFrame(third,kText,true,Text(R"({"event":"turn.accepted","sessionId":")"+Session()+R"(","turnId":1})"));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kTurnAccepted,third_generation),1U);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError,third_generation),0U);
}

RODAK_TEST("Real transport releases a partial message buffer on disconnect, error and reconnect") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    const std::vector<uint8_t> head(4096,' ');
    const unsigned baseline=large_blocks::Live();
    // A FIN frame announces its full size on the first chunk; the assembler reserves it at once.
    prepare_host::DeliverChunk(prepare_host::CurrentClient(),kText,true,head.data(),4096,60000,0);
    RODAK_CHECK_EQ(large_blocks::Live(),baseline+1);
    prepare_host::Disconnect(prepare_host::CurrentClient());
    RODAK_CHECK_EQ(large_blocks::Live(),baseline);

    RODAK_CHECK(f.transport->OpenAudioChannel());
    prepare_host::DeliverChunk(prepare_host::CurrentClient(),kText,true,head.data(),4096,60000,0);
    RODAK_CHECK_EQ(large_blocks::Live(),baseline+1);
    prepare_host::Disconnect(prepare_host::CurrentClient(),true);
    RODAK_CHECK_EQ(large_blocks::Live(),baseline);

    RODAK_CHECK(f.transport->OpenAudioChannel());
    prepare_host::DeliverChunk(prepare_host::CurrentClient(),kBinary,true,head.data(),4096,60000,0);
    RODAK_CHECK_EQ(large_blocks::Live(),baseline+1);
    RODAK_CHECK(f.transport->OpenAudioChannel());
    RODAK_CHECK_EQ(large_blocks::Live(),baseline);
    prepare_host::DeliverChunk(prepare_host::CurrentClient(),kBinary,true,head.data(),4096,60000,0);
    RODAK_CHECK_EQ(large_blocks::Live(),baseline+1);
    f.transport->CloseAudioChannel();
    f.transport->WaitForAudioChannelClosed();
    RODAK_CHECK_EQ(large_blocks::Live(),baseline);
    RODAK_CHECK_EQ(prepare_host::LiveClients(),0U);
}

RODAK_TEST("Real transport drops a preempted old-generation chunk instead of splicing the new message") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    void* first=prepare_host::CurrentClient();
    void* second=nullptr;
    uint32_t second_generation=0;
    // The old callback has passed its generation check; reconnect and start a new message
    // before it reaches the assembler.
    prepare_host::before_frame_lock=[&] {
        RODAK_CHECK(f.transport->OpenAudioChannel());
        second=prepare_host::CurrentClient();
        second_generation=f.transport->connection_generation();
        prepare_host::DeliverFrame(second,kText,false,Text(R"({"event":"turn.accepted",)"),8);
    };
    prepare_host::DeliverFrame(first,kCont,true,Text(R"("sessionId":"stale","turnId":9})"));
    RODAK_CHECK(!prepare_host::before_frame_lock);
    RODAK_CHECK(second!=nullptr && second!=first);
    prepare_host::DeliverFrame(second,kCont,true,Text(R"("sessionId":")"+Session()+R"(","turnId":2})"),8);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kTurnAccepted,second_generation),1U);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kTurnAccepted),1U);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError),0U);
}

RODAK_TEST("Real transport reconnects while another thread streams fragmented messages") {
    SocketFixture f;
    RODAK_CHECK(f.transport->PrepareInteraction());
    std::atomic<bool> stop{false};
    std::thread peer([&] {
        uint32_t epoch=0;
        while(!stop.load()) {
            void* client=nullptr; uint32_t generation=0;
            if(!prepare_host::OpenClient(client,generation)) { std::this_thread::yield(); continue; }
            const auto message=Text(R"({"event":"output.start","sessionId":"session-)"+std::to_string(generation)+
                                    R"(","playbackEpoch":)"+std::to_string(++epoch)+"}");
            const auto middle=message.begin()+static_cast<std::ptrdiff_t>(message.size()/2);
            prepare_host::DeliverFrame(client,kText,false,{message.begin(),middle},7);
            prepare_host::DeliverFrame(client,kPing,true,Text("p"));
            prepare_host::DeliverFrame(client,kCont,true,{middle,message.end()},7);
        }
    });
    bool progressed=true;
    for(int round=0;round<24 && progressed;++round) {
        if(!f.transport->OpenAudioChannel()) { progressed=false; break; }
        const uint32_t generation=f.transport->connection_generation();
        progressed=false;
        for(int spin=0;spin<2000000;++spin) {
            if(f.recorder.Count(VoiceInboundEventType::kSpeakingStarted,generation)!=0) { progressed=true; break; }
            std::this_thread::yield();
        }
    }
    stop.store(true);
    peer.join();
    RODAK_CHECK(progressed);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError),0U);
}

namespace {
// Feeds one chunk through the real SDK event callback and reports whether an exception
// escaped it; on the device that would unwind through the SDK's C frames.
bool EscapesCallback(void* client,int op_code,bool fin,const uint8_t* data,int len,int payload,int offset) {
    try {
        prepare_host::DeliverChunk(client,op_code,fin,data,len,payload,offset);
        return false;
    } catch(...) {
        return true;
    }
}
struct AllocationFailure {
    AllocationFailure(size_t exact,bool large) {
        large_blocks::rejected.store(0); large_blocks::largest.store(0);
        large_blocks::reject_exact.store(exact); large_blocks::reject_large.store(large);
    }
    ~AllocationFailure() { large_blocks::reject_exact.store(0); large_blocks::reject_large.store(false); }
};
}

RODAK_TEST("Real transport falls back when the 60000-byte reservation of a 4096-byte FIN first chunk fails") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    void* client=prepare_host::CurrentClient();
    const std::string accepted=R"({"event":"turn.accepted","sessionId":")"+Session()+R"(","turnId":)";
    const auto frame=Padded(accepted+"1}",60000);
    const unsigned baseline=large_blocks::Live();
    bool escaped=false;
    {
        // The next 60000-byte block fails once; the SDK chunk that announced it must not throw.
        AllocationFailure failure(60000,false);
        escaped=EscapesCallback(client,kText,true,frame.data(),4096,60000,0);
        RODAK_CHECK_EQ(large_blocks::rejected.load(),1U);
        RODAK_CHECK_FALSE(escaped);
        RODAK_CHECK_EQ(f.recorder.events.size(),0U);
    }
    // The 4096 bytes held are only what arrived, not the announced 60000.
    RODAK_CHECK_EQ(large_blocks::Live(),baseline);
    for(size_t offset=4096;offset<frame.size();offset+=4096) {
        const size_t len=std::min<size_t>(4096,frame.size()-offset);
        if(offset+len==frame.size()) {
            // Before delivery, which copies the text: growth reached the frame size, never above.
            RODAK_CHECK_EQ(large_blocks::largest.load(),60000U);
        }
        escaped=escaped || EscapesCallback(client,kText,true,frame.data()+offset,static_cast<int>(len),60000,static_cast<int>(offset));
        if(offset+len<frame.size()) RODAK_CHECK_EQ(f.recorder.events.size(),0U);
    }
    RODAK_CHECK_FALSE(escaped);
    // Bounded growth still completes the message exactly once.
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kTurnAccepted),1U);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError),0U);
    RODAK_CHECK_EQ(large_blocks::Live(),baseline);
}

RODAK_TEST("Real transport drops a message whose later append cannot allocate and assembles the next one") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    void* client=prepare_host::CurrentClient();
    const std::string accepted=R"({"event":"turn.accepted","sessionId":")"+Session()+R"(","turnId":)";
    const auto frame=Padded(accepted+"1}",60000);
    const auto head=Padded(accepted+"2}",30000);
    const std::vector<uint8_t> tail(30000,' ');
    const auto recovered=Padded(accepted+"4}",60000);
    const unsigned baseline=large_blocks::Live();
    bool escaped=false;
    {
        // No block of 32 KiB or more: the FIN reservation is refused, the first chunk still
        // lands, and an append past 32 KiB fails mid-frame.
        AllocationFailure failure(0,true);
        escaped=EscapesCallback(client,kText,true,frame.data(),4096,60000,0);
        RODAK_CHECK_EQ(large_blocks::rejected.load(),1U);
        for(size_t offset=4096;offset<frame.size();offset+=4096) {
            const size_t len=std::min<size_t>(4096,frame.size()-offset);
            escaped=escaped || EscapesCallback(client,kText,true,frame.data()+offset,static_cast<int>(len),60000,static_cast<int>(offset));
        }
        RODAK_CHECK(large_blocks::rejected.load()>1U);
        RODAK_CHECK_EQ(large_blocks::Live(),baseline);
        // Fragmented message: the continuation's growth past 32 KiB fails the same way.
        prepare_host::DeliverFrame(client,kText,false,head,4096);
        const unsigned before=large_blocks::rejected.load();
        for(size_t offset=0;offset<tail.size();offset+=4096) {
            const size_t len=std::min<size_t>(4096,tail.size()-offset);
            escaped=escaped || EscapesCallback(client,kCont,true,tail.data()+offset,static_cast<int>(len),30000,static_cast<int>(offset));
        }
        RODAK_CHECK(large_blocks::rejected.load()>before);
        // A small message assembles normally while large blocks are still unavailable.
        prepare_host::DeliverFrame(client,kText,true,Text(accepted+"3}"),16);
    }
    RODAK_CHECK_FALSE(escaped);
    // Neither truncated message was delivered, the tails did not splice, and no error was raised.
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kTurnAccepted),1U);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError),0U);
    RODAK_CHECK_EQ(large_blocks::Live(),baseline);
    // Once memory returns, the full-size message assembles with its single reservation.
    prepare_host::DeliverChunk(client,kText,true,recovered.data(),4096,60000,0);
    RODAK_CHECK_EQ(large_blocks::Live(),baseline+1);
    for(size_t offset=4096;offset<recovered.size();offset+=4096) {
        const size_t len=std::min<size_t>(4096,recovered.size()-offset);
        prepare_host::DeliverChunk(client,kText,true,recovered.data()+offset,static_cast<int>(len),60000,static_cast<int>(offset));
    }
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kTurnAccepted),2U);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError),0U);
    RODAK_CHECK_EQ(large_blocks::Live(),baseline);
}

namespace {
using prepare_host::GcEvent;
using prepare_host::Worker;
prepare_host::SocketOptions ThreadWorker(bool gated=false,bool finishes_first=false,bool lwip=true) {
    prepare_host::SocketOptions options;
    options.worker=Worker::kThread; options.worker_gated=gated;
    options.worker_finishes_first=finishes_first; options.cleanup_uses_lwip=lwip;
    return options;
}
// The single worker that has suspended so far.
void* SuspendedWorker() {
    void* worker=nullptr; unsigned count=0;
    for(const auto& event:prepare_host::GcTrace()) {
        if(event.kind==GcEvent::kSuspend) { worker=event.task; ++count; }
    }
    RODAK_CHECK_EQ(count,1U);
    RODAK_CHECK(worker!=nullptr && worker!=prepare_host::MainTask());
    return worker;
}
size_t CountKind(GcEvent::Kind kind) {
    size_t count=0;
    for(const auto& event:prepare_host::GcTrace()) count+=event.kind==kind;
    return count;
}
// The worker reads the detached client, registers LwIP while stopping it, publishes the cleared
// client, frees its own semaphore, and only then publishes finished and suspends.
std::vector<GcEvent> WithoutMutexTakes(std::vector<GcEvent> trace) {
    trace.erase(std::remove_if(trace.begin(),trace.end(),
        [](const GcEvent& event) { return event.kind==GcEvent::kMutexTake; }),trace.end());
    return trace;
}
void CheckWorkerOrder(void* worker,bool deleted) {
    std::vector<GcEvent> expected={{GcEvent::kMutexTake,worker},{GcEvent::kSemInit,worker},
        {GcEvent::kMutexTake,worker},{GcEvent::kSemFree,worker},{GcEvent::kMutexTake,worker},
        {GcEvent::kSuspend,worker}};
    if(deleted) expected.push_back({GcEvent::kDelete,worker});
    RODAK_CHECK(prepare_host::GcTraceOf(worker)==expected);
}
template<typename Predicate> bool Eventually(Predicate predicate) {
    for(int spin=0;spin<200000;++spin) {
        if(predicate()) return true;
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    return predicate();
}
void CheckClean(SocketFixture& f) {
    RODAK_CHECK_EQ(prepare_host::LiveWorkers(),0U);
    RODAK_CHECK_EQ(prepare_host::LiveClients(),0U);
    RODAK_CHECK_FALSE(f.transport->IsAudioChannelOpen());
}
}

RODAK_TEST("GC worker frees its own LwIP semaphore before finished and suspend, then a waiter deletes it") {
    SocketFixture f(ThreadWorker(false,true));
    RODAK_CHECK(f.Open());
    f.transport->CloseAudioChannel();
    // The worker has already completed and suspended; nothing has deleted it yet.
    void* worker=SuspendedWorker();
    RODAK_CHECK_EQ(prepare_host::LiveWorkers(),1U);
    RODAK_CHECK_FALSE(prepare_host::SemRegistered(worker));
    CheckWorkerOrder(worker,false);
    f.transport->WaitForAudioChannelClosed();
    CheckWorkerOrder(worker,true);
    const auto gc=prepare_host::Gc();
    RODAK_CHECK_EQ(gc.created,1U); RODAK_CHECK_EQ(gc.deleted,1U);
    RODAK_CHECK_EQ(gc.sem_inits,1U); RODAK_CHECK_EQ(gc.sem_frees,1U);
    RODAK_CHECK_EQ(gc.sem_deinit_calls,1U); RODAK_CHECK_EQ(gc.freed_by_delete,0U);
    // The business task never touched LwIP TLS.
    RODAK_CHECK_FALSE(prepare_host::SemRegistered(prepare_host::MainTask()));
    CheckClean(f);
    // The channel reopens after the asynchronous cleanup.
    RODAK_CHECK(f.transport->OpenAudioChannel());
    RODAK_CHECK(f.transport->IsAudioChannelOpen());
}

RODAK_TEST("GC worker that registered no LwIP semaphore frees nothing and allocates nothing") {
    SocketFixture f(ThreadWorker(false,true,false));
    RODAK_CHECK(f.Open());
    f.transport->CloseAudioChannel();
    f.transport->WaitForAudioChannelClosed();
    const auto gc=prepare_host::Gc();
    RODAK_CHECK_EQ(gc.created,1U); RODAK_CHECK_EQ(gc.deleted,1U);
    RODAK_CHECK_EQ(gc.sem_deinit_calls,1U);
    RODAK_CHECK_EQ(gc.sem_inits,0U); RODAK_CHECK_EQ(gc.sem_frees,0U); RODAK_CHECK_EQ(gc.freed_by_delete,0U);
    CheckClean(f);
}

RODAK_TEST("Failed GC worker creation cleans up inline on the waiter without touching its LwIP TLS") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    void* const waiter=reinterpret_cast<void*>(0x7001);
    unsigned clients_after_close=0;
    std::thread business([&] {
        prepare_host::TaskIdentity identity(waiter);
        f.transport->CloseAudioChannel();
        clients_after_close=prepare_host::LiveClients();
        f.transport->WaitForAudioChannelClosed();
    });
    business.join();
    RODAK_CHECK_EQ(clients_after_close,1U);
    const auto gc=prepare_host::Gc();
    RODAK_CHECK_EQ(gc.created,0U); RODAK_CHECK_EQ(gc.deleted,0U);
    // The waiter's stop registered its semaphore, and it stays registered for the waiter's own use.
    RODAK_CHECK_EQ(gc.sem_inits,1U); RODAK_CHECK(prepare_host::SemRegistered(waiter));
    RODAK_CHECK_EQ(gc.sem_deinit_calls,0U); RODAK_CHECK_EQ(gc.sem_frees,0U);
    RODAK_CHECK_EQ(CountKind(GcEvent::kSuspend),0U);
    CheckClean(f);
    RODAK_CHECK(f.transport->OpenAudioChannel());
}

RODAK_TEST("Two waiters on a running GC worker delete it exactly once") {
    SocketFixture f(ThreadWorker(true));
    RODAK_CHECK(f.Open());
    f.transport->CloseAudioChannel();
    RODAK_CHECK_EQ(prepare_host::LiveWorkers(),1U);
    std::atomic<unsigned> returned{0};
    std::vector<std::thread> waiters;
    for(uintptr_t id:{0x7101,0x7102}) {
        waiters.emplace_back([&,id] {
            prepare_host::TaskIdentity identity(reinterpret_cast<void*>(id));
            f.transport->WaitForAudioChannelClosed();
            returned.fetch_add(1);
        });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    RODAK_CHECK_EQ(returned.load(),0U);
    prepare_host::ReleaseWorkers();
    for(auto& waiter:waiters) waiter.join();
    RODAK_CHECK_EQ(returned.load(),2U);
    void* worker=SuspendedWorker();
    CheckWorkerOrder(worker,true);
    const auto gc=prepare_host::Gc();
    RODAK_CHECK_EQ(gc.created,1U); RODAK_CHECK_EQ(gc.deleted,1U);
    RODAK_CHECK_EQ(gc.sem_frees,1U); RODAK_CHECK_EQ(gc.freed_by_delete,0U);
    RODAK_CHECK_FALSE(prepare_host::SemRegistered(reinterpret_cast<void*>(0x7101)));
    RODAK_CHECK_FALSE(prepare_host::SemRegistered(reinterpret_cast<void*>(0x7102)));
    CheckClean(f);
}

RODAK_TEST("Two waiters after failed GC worker creation run the inline cleanup exactly once") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    f.transport->CloseAudioChannel();
    std::vector<std::thread> waiters;
    for(uintptr_t id:{0x7201,0x7202}) {
        waiters.emplace_back([&,id] {
            prepare_host::TaskIdentity identity(reinterpret_cast<void*>(id));
            f.transport->WaitForAudioChannelClosed();
        });
    }
    for(auto& waiter:waiters) waiter.join();
    // A second stop/destroy of the detached client would abort in the fake client registry.
    const auto gc=prepare_host::Gc();
    RODAK_CHECK_EQ(gc.sem_inits,1U); RODAK_CHECK_EQ(gc.sem_deinit_calls,0U);
    RODAK_CHECK(prepare_host::SemRegistered(reinterpret_cast<void*>(0x7201)) !=
                prepare_host::SemRegistered(reinterpret_cast<void*>(0x7202)));
    CheckClean(f);
}

RODAK_TEST("Transport destruction waits for a running GC worker and deletes it") {
    SocketFixture f(ThreadWorker(true));
    RODAK_CHECK(f.Open());
    f.transport->CloseAudioChannel();
    std::atomic<bool> destroyed{false};
    std::thread owner([&] { f.transport.reset(); destroyed.store(true); });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    RODAK_CHECK_FALSE(destroyed.load());
    RODAK_CHECK_EQ(prepare_host::LiveWorkers(),1U);
    prepare_host::ReleaseWorkers();
    owner.join();
    RODAK_CHECK(destroyed.load());
    CheckWorkerOrder(SuspendedWorker(),true);
    const auto gc=prepare_host::Gc();
    RODAK_CHECK_EQ(gc.created,1U); RODAK_CHECK_EQ(gc.deleted,1U); RODAK_CHECK_EQ(gc.sem_frees,1U);
    RODAK_CHECK_EQ(prepare_host::LiveWorkers(),0U);
    RODAK_CHECK_EQ(prepare_host::LiveClients(),0U);
    RODAK_CHECK_EQ(prepare_host::LiveSemaphores(),0U);
}

RODAK_TEST("Transport destruction deletes an already suspended GC worker") {
    SocketFixture f(ThreadWorker(false,true));
    RODAK_CHECK(f.Open());
    f.transport->CloseAudioChannel();
    RODAK_CHECK_EQ(prepare_host::LiveWorkers(),1U);
    f.transport.reset();
    CheckWorkerOrder(SuspendedWorker(),true);
    RODAK_CHECK_EQ(prepare_host::Gc().deleted,1U);
    RODAK_CHECK_EQ(prepare_host::LiveWorkers(),0U);
    RODAK_CHECK_EQ(prepare_host::LiveSemaphores(),0U);
}

RODAK_TEST("A GC worker that waits on its own transport returns instead of waiting for itself") {
    SocketFixture f(ThreadWorker(true));
    RODAK_CHECK(f.Open());
    std::atomic<bool> self_returned{false};
    prepare_host::during_worker_stop=[&] {
        f.transport->WaitForAudioChannelClosed();
        self_returned.store(true);
    };
    f.transport->CloseAudioChannel();
    prepare_host::ReleaseWorkers();
    RODAK_CHECK(Eventually([] { return CountKind(GcEvent::kSuspend)==1; }));
    RODAK_CHECK(self_returned.load());
    // The self-call neither deleted the worker nor freed anything on its behalf.
    void* worker=SuspendedWorker();
    RODAK_CHECK_EQ(prepare_host::Gc().deleted,0U);
    f.transport->WaitForAudioChannelClosed();
    const std::vector<GcEvent> expected={{GcEvent::kSemInit,worker},{GcEvent::kSemFree,worker},
        {GcEvent::kSuspend,worker},{GcEvent::kDelete,worker}};
    RODAK_CHECK(WithoutMutexTakes(prepare_host::GcTraceOf(worker))==expected);
    RODAK_CHECK_EQ(prepare_host::Gc().sem_frees,1U);
    CheckClean(f);
}

RODAK_TEST("GC worker LwIP release precedes the finished state any waiter can observe") {
    SocketFixture f(ThreadWorker(true));
    RODAK_CHECK(f.Open());
    std::atomic<bool> pending_at_free{false};
    void* worker=nullptr;
    prepare_host::before_sem_free=[&] {
        worker=prepare_host::CurrentTask();
        // Freeing runs on the worker while the cleanup is still unfinished for every waiter.
        pending_at_free.store(prepare_host::LiveWorkers()==1 && CountKind(GcEvent::kSuspend)==0 &&
                              prepare_host::SemRegistered(worker));
    };
    f.transport->CloseAudioChannel();
    prepare_host::ReleaseWorkers();
    f.transport->WaitForAudioChannelClosed();
    RODAK_CHECK(pending_at_free.load());
    RODAK_CHECK(worker==SuspendedWorker());
    CheckClean(f);
}

RODAK_TEST("Repeated open and close with concurrent GC workers releases every worker and semaphore") {
    SocketFixture f(ThreadWorker());
    RODAK_CHECK(f.transport->PrepareInteraction());
    constexpr unsigned kRounds=16;
    for(unsigned round=0;round<kRounds;++round) {
        RODAK_CHECK(f.transport->OpenAudioChannel());
        f.transport->CloseAudioChannel();
    }
    f.transport->WaitForAudioChannelClosed();
    const auto gc=prepare_host::Gc();
    RODAK_CHECK_EQ(gc.created,kRounds); RODAK_CHECK_EQ(gc.deleted,kRounds);
    RODAK_CHECK_EQ(gc.sem_inits,kRounds); RODAK_CHECK_EQ(gc.sem_frees,kRounds);
    RODAK_CHECK_EQ(gc.freed_by_delete,0U);
    RODAK_CHECK_FALSE(prepare_host::SemRegistered(prepare_host::MainTask()));
    for(const auto& event:prepare_host::GcTrace()) {
        RODAK_CHECK(event.task!=prepare_host::MainTask());
    }
    CheckClean(f);
}

namespace prepare_host {
std::vector<std::vector<uint8_t>> SentBinaries();
void FailNextSend();
unsigned FailingSendDispatches();
unsigned FailingSendDispatchesUnderClientMutex();
}
namespace {
rodakos::VoiceAudioPacket Packet(size_t size) {
    rodakos::VoiceAudioPacket packet; packet.payload.assign(size,0x33); return packet;
}
}

RODAK_TEST("Transport creates exactly three semaphores and deletes all of them") {
    {
        Fixture f;
        RODAK_CHECK_EQ(prepare_host::LiveSemaphores(),3U);
        RODAK_CHECK(f.transport->Start());
        f.transport.reset();
        RODAK_CHECK_EQ(prepare_host::LiveSemaphores(),0U);
    }
    // A fourth creation would fail here; none is attempted.
    Fixture f(4);
    RODAK_CHECK_EQ(prepare_host::LiveSemaphores(),3U);
    RODAK_CHECK(f.transport->Start());
}

RODAK_TEST("Inbound output state follows the session gate without mirrored fields") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    void* client=prepare_host::CurrentClient();
    // No output yet: audio is ignored, not an error.
    prepare_host::DeliverFrame(client,kBinary,true,Rav1(1,16));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kAudio),0U);
    StartOutput(f,1);
    prepare_host::DeliverFrame(client,kBinary,true,Rav1(1,16));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kAudio),1U);
    RODAK_CHECK_EQ(f.recorder.Last().playback_epoch,1U);
    // turn.accepted while a reply plays is dropped.
    prepare_host::DeliverFrame(client,kText,true,Text(R"({"event":"turn.accepted","sessionId":")"+Session()+R"(","turnId":1})"));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kTurnAccepted),0U);
    // output.stop without an epoch reports the active one.
    prepare_host::DeliverFrame(client,kText,true,Text(R"({"event":"output.stop","sessionId":")"+Session()+R"("})"));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kSpeakingStopped),1U);
    RODAK_CHECK_EQ(f.recorder.Last().playback_epoch,1U);
    prepare_host::DeliverFrame(client,kText,true,Text(R"({"event":"output.stop","sessionId":")"+Session()+R"("})"));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kSpeakingStopped),1U);
    prepare_host::DeliverFrame(client,kBinary,true,Rav1(2,16));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kAudio),1U);
    prepare_host::DeliverFrame(client,kText,true,Text(R"({"event":"turn.accepted","sessionId":")"+Session()+R"(","turnId":1})"));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kTurnAccepted),1U);
    // A newer epoch restarts output; an old audio sequence is still refused.
    prepare_host::DeliverFrame(client,kText,true,Text(R"({"event":"output.start","sessionId":")"+Session()+R"(","playbackEpoch":2})"));
    prepare_host::DeliverFrame(client,kBinary,true,Rav1(1,16));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kAudio),1U);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError),1U);
    RODAK_CHECK(f.transport->OpenAudioChannel());
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError,f.transport->connection_generation()),0U);
}

RODAK_TEST("Local realtime exit emits session.end and manual input still emits input.stop") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    const auto generation = f.transport->connection_generation();
    RODAK_CHECK(f.transport->SendStartListening(rodakos::VoiceListeningMode::kManualStop, generation));
    RODAK_CHECK(f.transport->SendStopListening(generation));
    RODAK_CHECK_EQ(prepare_host::SentTexts().back(),
                   R"({"event":"input.stop","sessionId":")" + Session() + R"("})");
    RODAK_CHECK(f.transport->SendStartListening(rodakos::VoiceListeningMode::kRealtime, generation));
    const auto count = prepare_host::SentTexts().size();
    RODAK_CHECK_FALSE(f.transport->SendSessionEnd(generation + 1));
    RODAK_CHECK(f.transport->SendSessionEnd(generation));
    RODAK_CHECK_EQ(prepare_host::SentTexts().size(), count + 1);
    RODAK_CHECK_EQ(prepare_host::SentTexts().back(),
                   R"({"event":"session.end","sessionId":")" + Session() + R"(","reason":"local-stop"})");
}

RODAK_TEST("A server interruption carries the paired playback epoch and reason") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    StartOutput(f, 1);
    prepare_host::DeliverFrame(prepare_host::CurrentClient(), kText, true,
        Text(R"({"event":"output.stop","sessionId":")" + Session() +
             R"(","playbackEpoch":1,"reason":"interrupted"})"));
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kSpeakingStopped), 1U);
    RODAK_CHECK_EQ(f.recorder.Last().playback_epoch, 1U);
    RODAK_CHECK_EQ(f.recorder.Last().payload, std::string("interrupted"));
}

RODAK_TEST("SendAudio numbers RAV1 frames from one per connection") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    const uint32_t generation=f.transport->connection_generation();
    RODAK_CHECK(f.transport->SendAudio(Packet(20),generation));
    RODAK_CHECK(f.transport->SendAudio(Packet(0),generation));
    RODAK_CHECK(f.transport->SendAudio(Packet(300),generation));
    auto frames=prepare_host::SentBinaries();
    RODAK_CHECK_EQ(frames.size(),2U);
    RODAK_CHECK_EQ(frames[0].size(),32U);
    RODAK_CHECK(std::memcmp(frames[0].data(),Rav1(1,20).data(),12)==0);
    RODAK_CHECK_EQ(frames[1].size(),312U);
    RODAK_CHECK(std::memcmp(frames[1].data(),Rav1(2,300).data(),12)==0);
    RODAK_CHECK_FALSE(f.transport->SendAudio(Packet(20),generation+1));
    RODAK_CHECK(f.transport->OpenAudioChannel());
    RODAK_CHECK(f.transport->SendAudio(Packet(8),f.transport->connection_generation()));
    frames=prepare_host::SentBinaries();
    RODAK_CHECK_EQ(frames.size(),3U);
    RODAK_CHECK(std::memcmp(frames[2].data(),Rav1(1,8).data(),12)==0);
}

RODAK_TEST("A failing SendText and SendAudio report ERROR and DISCONNECTED under the SDK lock") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    uint32_t generation=f.transport->connection_generation();
    prepare_host::FailNextSend();
    // The inbound callback claims the failure first, so the caller sees it as already reported.
    RODAK_CHECK(f.transport->SendStartListening(rodakos::VoiceListeningMode::kAutoStop,generation));
    RODAK_CHECK_EQ(prepare_host::FailingSendDispatches(),2U);
    RODAK_CHECK_EQ(prepare_host::FailingSendDispatchesUnderClientMutex(),2U);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError,generation),1U);
    RODAK_CHECK_FALSE(f.transport->IsAudioChannelOpen());
    RODAK_CHECK_EQ(f.transport->last_failure().transport_generation,generation);

    RODAK_CHECK(f.transport->OpenAudioChannel());
    generation=f.transport->connection_generation();
    prepare_host::FailNextSend();
    RODAK_CHECK(f.transport->SendAudio(Packet(40),generation));
    RODAK_CHECK_EQ(prepare_host::FailingSendDispatches(),4U);
    RODAK_CHECK_EQ(prepare_host::FailingSendDispatchesUnderClientMutex(),4U);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError,generation),1U);
    RODAK_CHECK_FALSE(f.transport->IsAudioChannelOpen());
    // The inbound claim already reported this generation; a later send neither writes nor reports.
    const size_t sent_before=prepare_host::SentBinaries().size();
    RODAK_CHECK(f.transport->SendAudio(Packet(40),generation));
    RODAK_CHECK_EQ(prepare_host::SentBinaries().size(),sent_before);
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError,generation),1U);

    f.transport->CloseAudioChannel();
    f.transport->WaitForAudioChannelClosed();
    RODAK_CHECK(f.transport->OpenAudioChannel());
    RODAK_CHECK(f.transport->IsAudioChannelOpen());
}

RODAK_TEST("Senders and the SDK callback thread share one lock order (TSan)") {
    SocketFixture f;
    RODAK_CHECK(f.Open());
    void* client=prepare_host::CurrentClient();
    const uint32_t generation=f.transport->connection_generation();
    StartOutput(f,1);
    std::atomic<bool> stop{false};
    // The callback thread holds client->lock, then takes mutex_; the sender holds client_mutex_,
    // then client->lock, then mutex_. A merged sender and state lock would invert the order.
    std::thread sdk([&] {
        uint32_t sequence=0;
        while(!stop.load()) prepare_host::DeliverFrame(client,kBinary,true,Rav1(++sequence,8));
    });
    for(int i=0;i<200;++i) RODAK_CHECK(f.transport->SendAudio(Packet(8),generation));
    prepare_host::FailNextSend();
    RODAK_CHECK(f.transport->SendAudio(Packet(8),generation));
    stop.store(true);
    sdk.join();
    RODAK_CHECK_EQ(f.recorder.Count(VoiceInboundEventType::kError,generation),1U);
    RODAK_CHECK_FALSE(f.transport->IsAudioChannelOpen());
}
