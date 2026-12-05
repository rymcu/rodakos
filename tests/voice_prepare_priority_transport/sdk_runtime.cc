#include "sdk_runtime.h"
#include "transport_sdk.h"
#include "phone_os/device_cloud_config.h"
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

// The host lock makes socket-mode tests meaningful under TSan; depth still rejects re-entry
// of a non-recursive FreeRTOS mutex by its holder.
struct PrepareSemaphore { unsigned depth=0; bool recursive=false; std::recursive_mutex lock; };
namespace {
unsigned creation=0, fail_creation=0, live_semaphores=0, critical_depth=0, cloud_calls=0, cloud_returns=0;
bool fail_open_take=false;
PrepareSemaphore* open_mutex=nullptr;
PrepareSemaphore* frame_mutex=nullptr;
std::mutex event_lock;
struct FakeClient {
    esp_event_handler_t handler=nullptr; void* arg=nullptr;
    bool started=false, connected=false, connect_dispatched=false, open_sent=false, ready_dispatched=false;
    bool ready_done=false; uint32_t generation=0;
};
std::mutex socket_lock;
bool socket_mode=false;
prepare_host::SocketOptions socket_options;
std::map<uintptr_t,FakeClient> clients;
uintptr_t next_client=0x1000, current_client=0;
uint32_t session_generation=0;
std::vector<std::string> sent_texts;
std::vector<bool> priority_open_states;
std::vector<unsigned> cloud_returns_at_priority_reads;
[[noreturn]] void Fail(const char* message) { std::fprintf(stderr,"HOST_CONTRACT: %s\n",message); std::abort(); }
void Check(bool value,const char* message) { if(!value) Fail(message); }
SemaphoreHandle_t Create(bool recursive) {
    if(++creation==fail_creation) return nullptr;
    auto* value=new PrepareSemaphore; value->recursive=recursive; ++live_semaphores;
    // Construction order in RodakRealtimeVoiceTransport: mutex_, client_mutex_, open_mutex_, frame_mutex_.
    if(creation==3) open_mutex=value;
    if(creation==4) frame_mutex=value;
    return value;
}
void Dispatch(uintptr_t id,int32_t event,esp_websocket_event_data_t& data) {
    esp_event_handler_t handler=nullptr; void* arg=nullptr;
    {
        std::lock_guard<std::mutex> lock(socket_lock);
        auto found=clients.find(id);
        if(found==clients.end() || found->second.handler==nullptr) return;
        handler=found->second.handler; arg=found->second.arg;
    }
    data.client=reinterpret_cast<void*>(id);
    handler(arg,"WEBSOCKET_EVENTS",event,&data);
}
FakeClient& Client(esp_websocket_client_handle_t handle) {
    auto found=clients.find(reinterpret_cast<uintptr_t>(handle));
    Check(found!=clients.end(),"unknown websocket client");
    return found->second;
}
void DeliverReady(uintptr_t id) {
    const std::string generation=std::to_string(session_generation);
    const std::string text=R"({"event":"session.ready","protocol":"rodak-realtime-voice","protocolVersion":1,"generation":)"+generation+
        R"(,"transport":"websocket","sessionId":"session-)"+generation+
        R"(","downlink":{"codec":"opus","channels":1,"sampleRateHz":24000,"frameDurationMs":60}})";
    std::vector<uint8_t> bytes(text.begin(),text.end());
    void* client=reinterpret_cast<void*>(id);
    if(!socket_options.ready_fragmented) {
        prepare_host::DeliverFrame(client,WS_TRANSPORT_OPCODES_TEXT,true,bytes,socket_options.ready_chunk);
        return;
    }
    const auto middle=bytes.begin()+static_cast<std::ptrdiff_t>(bytes.size()/2);
    prepare_host::DeliverFrame(client,WS_TRANSPORT_OPCODES_TEXT,false,{bytes.begin(),middle},socket_options.ready_chunk);
    prepare_host::DeliverFrame(client,0x9,true,{'p','i','n','g'});
    prepare_host::DeliverFrame(client,WS_TRANSPORT_OPCODES_CONT,true,{middle,bytes.end()},socket_options.ready_chunk);
}
}
namespace prepare_host {
std::function<void()> after_cloud_return;
std::function<void()> before_frame_lock;
void Reset(unsigned fail) {
    Check(live_semaphores==0,"previous transport still alive");
    creation=0; fail_creation=fail; open_mutex=nullptr; frame_mutex=nullptr; fail_open_take=false; ClearTrace();
    std::lock_guard<std::mutex> lock(socket_lock);
    socket_mode=false; socket_options={}; clients.clear(); current_client=0; session_generation=0;
    sent_texts.clear(); before_frame_lock={};
}
void EnableSocket(SocketOptions options) {
    std::lock_guard<std::mutex> lock(socket_lock);
    socket_mode=true; socket_options=options;
}
void* CurrentClient() { std::lock_guard<std::mutex> lock(socket_lock); return reinterpret_cast<void*>(current_client); }
unsigned LiveClients() { std::lock_guard<std::mutex> lock(socket_lock); return static_cast<unsigned>(clients.size()); }
bool OpenClient(void*& client,uint32_t& generation) {
    std::lock_guard<std::mutex> lock(socket_lock);
    auto found=clients.find(current_client);
    if(found==clients.end() || !found->second.ready_done || !found->second.connected) return false;
    client=reinterpret_cast<void*>(current_client); generation=found->second.generation; return true;
}
uint32_t SessionGeneration() { std::lock_guard<std::mutex> lock(socket_lock); return session_generation; }
const std::vector<std::string>& SentTexts() { return sent_texts; }
void DeliverChunk(void* client,int op_code,bool fin,const uint8_t* data,int data_len,int payload_len,int payload_offset) {
    esp_websocket_event_data_t event;
    event.data_ptr=reinterpret_cast<const char*>(data); event.data_len=data_len;
    event.payload_len=payload_len; event.payload_offset=payload_offset; event.op_code=op_code; event.fin=fin;
    Dispatch(reinterpret_cast<uintptr_t>(client),WEBSOCKET_EVENT_DATA,event);
}
void DeliverFrame(void* client,int op_code,bool fin,const std::vector<uint8_t>& frame,size_t chunk) {
    const size_t step=chunk==0 ? frame.size() : chunk;
    for(size_t offset=0;offset<frame.size();offset+=step) {
        const size_t length=std::min(step,frame.size()-offset);
        DeliverChunk(client,op_code,fin,frame.data()+offset,static_cast<int>(length),
                     static_cast<int>(frame.size()),static_cast<int>(offset));
    }
}
void Disconnect(void* client,bool error) {
    {
        std::lock_guard<std::mutex> lock(socket_lock);
        auto found=clients.find(reinterpret_cast<uintptr_t>(client));
        if(found==clients.end()) return;
        found->second.connected=false;
    }
    esp_websocket_event_data_t event;
    Dispatch(reinterpret_cast<uintptr_t>(client),error ? WEBSOCKET_EVENT_ERROR : WEBSOCKET_EVENT_DISCONNECTED,event);
}
void ClearTrace() { priority_open_states.clear(); cloud_returns_at_priority_reads.clear(); cloud_calls=0; cloud_returns=0; after_cloud_return={}; }
void FailOpenTakeOnce() { fail_open_take=true; }
bool OpenHeld() { return open_mutex && open_mutex->depth!=0; }
unsigned LiveSemaphores() { return live_semaphores; }
unsigned CloudCalls() { return cloud_calls; }
const std::vector<bool>& PriorityOpenStates() { return priority_open_states; }
const std::vector<unsigned>& CloudReturnsAtPriorityReads() { return cloud_returns_at_priority_reads; }
}
void prepare_enter_critical(portMUX_TYPE* mux) {
    Check(mux && mux->locked==0,"nested observer lock"); mux->locked=1; ++critical_depth;
}
void prepare_exit_critical(portMUX_TYPE* mux) {
    Check(mux && mux->locked==1 && critical_depth==1,"observer unlock mismatch"); mux->locked=0; --critical_depth;
}
TaskHandle_t xTaskGetCurrentTaskHandle() { return reinterpret_cast<void*>(1); }
namespace {
bool SocketMode() { std::lock_guard<std::mutex> lock(socket_lock); return socket_mode; }
}
int eTaskGetState(TaskHandle_t) { Fail("Prepare must not query a cleanup worker"); }
UBaseType_t uxTaskPriorityGet(TaskHandle_t handle) {
    Check(handle==nullptr,"priority query must be self/null");
    Check(critical_depth==0,"priority getter under observer lock");
    priority_open_states.push_back(prepare_host::OpenHeld());
    cloud_returns_at_priority_reads.push_back(cloud_returns); return 4;
}
const char* pcTaskGetName(TaskHandle_t handle) { Check(handle==nullptr,"name query must be self/null"); return "wake_notify"; }
SemaphoreHandle_t xSemaphoreCreateMutex() { return Create(false); }
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex() { return Create(true); }
BaseType_t xSemaphoreTake(SemaphoreHandle_t value,TickType_t) {
    if(value==open_mutex && fail_open_take) { fail_open_take=false; return pdFALSE; }
    if(value==frame_mutex && prepare_host::before_frame_lock) {
        auto hook=std::move(prepare_host::before_frame_lock); prepare_host::before_frame_lock={}; hook();
    }
    Check(value!=nullptr,"null semaphore take");
    value->lock.lock();
    Check(value->recursive || value->depth==0,"unexpected semaphore contention"); ++value->depth; return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t value) {
    Check(value && value->depth,"unheld semaphore give"); --value->depth; value->lock.unlock(); return pdTRUE;
}
BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t v,TickType_t t) { Check(v && v->recursive,"not recursive");return xSemaphoreTake(v,t); }
BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t v) { return xSemaphoreGive(v); }
void vSemaphoreDelete(SemaphoreHandle_t value) {
    Check(value && value->depth==0,"delete held semaphore"); if(value==open_mutex) open_mutex=nullptr;delete value;--live_semaphores;
}
EventGroupHandle_t xEventGroupCreate() { return new EventBits_t(0); }
void vEventGroupDelete(EventGroupHandle_t v) { delete v; }
EventBits_t xEventGroupSetBits(EventGroupHandle_t v,EventBits_t bits) { std::lock_guard<std::mutex> lock(event_lock); return *v|=bits; }
EventBits_t xEventGroupClearBits(EventGroupHandle_t v,EventBits_t bits) { std::lock_guard<std::mutex> lock(event_lock); auto old=*v;*v&=~bits;return old; }
EventBits_t xEventGroupWaitBits(EventGroupHandle_t v,EventBits_t bits,BaseType_t clear,BaseType_t,TickType_t) {
    if(!SocketMode()) Fail("Prepare must not wait for websocket events");
    // The transport's kConnectedBit and kSessionReadyBit: the peer answers only the wait that expects it.
    uintptr_t connect=0, ready=0;
    {
        std::lock_guard<std::mutex> lock(socket_lock);
        auto found=clients.find(current_client);
        if(found!=clients.end()) {
            auto& client=found->second;
            if((bits & BIT0) && client.started && !client.connect_dispatched) {
                client.connect_dispatched=true; client.connected=true; connect=current_client;
            }
            if((bits & BIT1) && client.connected && client.open_sent && !client.ready_dispatched) {
                client.ready_dispatched=true; ready=current_client;
            }
        }
    }
    if(connect) { esp_websocket_event_data_t event; Dispatch(connect,WEBSOCKET_EVENT_CONNECTED,event); }
    if(ready) {
        DeliverReady(ready);
        std::lock_guard<std::mutex> lock(socket_lock);
        auto found=clients.find(ready);
        if(found!=clients.end()) found->second.ready_done=true;
    }
    std::lock_guard<std::mutex> lock(event_lock);
    const EventBits_t value=*v;
    if(clear && (value & bits)) *v&=~bits;
    return value;
}
BaseType_t xTaskCreateWithCaps(TaskFunction_t,const char*,unsigned,void*,UBaseType_t,TaskHandle_t*,UBaseType_t) {
    if(SocketMode()) return pdFAIL;
    Fail("Prepare must not create a websocket worker");
}
void vTaskSuspend(TaskHandle_t) { Fail("Prepare must not suspend task"); }
void vTaskDeleteWithCaps(TaskHandle_t) { Fail("Prepare must not delete task"); }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t) { Fail("Prepare must not query stack watermark"); }
size_t heap_caps_get_free_size(unsigned) { if(SocketMode()) return 0; Fail("Prepare must not query physical heap"); }
size_t heap_caps_get_minimum_free_size(unsigned) { if(SocketMode()) return 0; Fail("Prepare must not query physical heap"); }
size_t heap_caps_get_largest_free_block(unsigned) { if(SocketMode()) return 0; Fail("Prepare must not query physical heap"); }
esp_websocket_client_handle_t esp_websocket_client_init(const esp_websocket_client_config_t* config) {
    std::lock_guard<std::mutex> lock(socket_lock);
    if(!socket_mode) Fail("unexpected websocket init");
    Check(config && config->uri && config->disable_auto_reconnect,"invalid websocket config");
    current_client=next_client++; clients[current_client]={};
    return reinterpret_cast<void*>(current_client);
}
esp_err_t esp_websocket_client_start(esp_websocket_client_handle_t handle) {
    std::lock_guard<std::mutex> lock(socket_lock);
    if(!socket_mode) Fail("unexpected websocket start");
    Client(handle).started=true; return ESP_OK;
}
esp_err_t esp_websocket_client_stop(esp_websocket_client_handle_t handle) {
    std::lock_guard<std::mutex> lock(socket_lock);
    if(!socket_mode) Fail("unexpected websocket stop");
    auto& client=Client(handle); client.started=false; client.connected=false; return ESP_OK;
}
esp_err_t esp_websocket_client_destroy(esp_websocket_client_handle_t handle) {
    std::lock_guard<std::mutex> lock(socket_lock);
    if(!socket_mode) Fail("unexpected websocket destroy");
    Client(handle);
    clients.erase(reinterpret_cast<uintptr_t>(handle));
    if(current_client==reinterpret_cast<uintptr_t>(handle)) current_client=0;
    return ESP_OK;
}
bool esp_websocket_client_is_connected(esp_websocket_client_handle_t handle) {
    std::lock_guard<std::mutex> lock(socket_lock);
    if(!socket_mode) Fail("unexpected websocket query");
    return Client(handle).connected;
}
int esp_websocket_client_send_bin(esp_websocket_client_handle_t,const char*,int,TickType_t) { Fail("unexpected websocket send"); }
int esp_websocket_client_send_text(esp_websocket_client_handle_t handle,const char* text,int length,TickType_t) {
    std::lock_guard<std::mutex> lock(socket_lock);
    if(!socket_mode) Fail("unexpected websocket send");
    auto& client=Client(handle);
    const std::string message(text,static_cast<size_t>(length));
    sent_texts.push_back(message);
    const auto key=message.find("\"generation\":");
    if(message.find("\"session.open\"")!=std::string::npos && key!=std::string::npos) {
        session_generation=static_cast<uint32_t>(std::strtoul(message.c_str()+key+13,nullptr,10));
        client.generation=session_generation;
        client.open_sent=true;
    }
    return length;
}
esp_err_t esp_websocket_register_events(esp_websocket_client_handle_t handle,int,esp_event_handler_t handler,void* arg) {
    std::lock_guard<std::mutex> lock(socket_lock);
    if(!socket_mode) Fail("unexpected websocket register");
    auto& client=Client(handle); client.handler=handler; client.arg=arg; return ESP_OK;
}
esp_err_t esp_websocket_unregister_events(esp_websocket_client_handle_t handle,int,esp_event_handler_t) {
    std::lock_guard<std::mutex> lock(socket_lock);
    if(!socket_mode) Fail("unexpected websocket unregister");
    auto& client=Client(handle); client.handler=nullptr; client.arg=nullptr; return ESP_OK;
}

extern "C" bool __real__ZN7rodakos24DeviceCloudConfigService18PrepareVoiceConfigERNS_17DeviceCloudConfigERKSt8functionIFbvEEPNS_19CloudDiagnosticCodeE(
    rodakos::DeviceCloudConfigService*,rodakos::DeviceCloudConfig&,const std::function<bool()>&,rodakos::CloudDiagnosticCode*);
extern "C" bool __wrap__ZN7rodakos24DeviceCloudConfigService18PrepareVoiceConfigERNS_17DeviceCloudConfigERKSt8functionIFbvEEPNS_19CloudDiagnosticCodeE(
    rodakos::DeviceCloudConfigService* self,rodakos::DeviceCloudConfig& config,const std::function<bool()>& guard,rodakos::CloudDiagnosticCode* failure) {
    ++cloud_calls; Check(prepare_host::OpenHeld(),"Cloud preparation must hold transport open mutex");
    const bool result=__real__ZN7rodakos24DeviceCloudConfigService18PrepareVoiceConfigERNS_17DeviceCloudConfigERKSt8functionIFbvEEPNS_19CloudDiagnosticCodeE(self,config,guard,failure);
    ++cloud_returns;
    if(prepare_host::after_cloud_return) prepare_host::after_cloud_return();
    return result;
}
