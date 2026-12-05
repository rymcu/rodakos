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
#include <atomic>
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
unsigned Live() {
    std::lock_guard<std::mutex> guard(lock); unsigned count=0;
    for(void* slot:slots) count+=slot!=nullptr;
    return count;
}
void* Allocate(size_t size) noexcept {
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
