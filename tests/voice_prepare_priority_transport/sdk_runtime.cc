#include "sdk_runtime.h"
#include "transport_sdk.h"
#include "phone_os/device_cloud_config.h"
#include "lwip/api.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// The host lock makes socket-mode tests meaningful under TSan; depth still rejects re-entry
// of a non-recursive FreeRTOS mutex by its holder.
struct PrepareSemaphore { unsigned depth=0; bool recursive=false; std::recursive_mutex lock; };
namespace {
unsigned creation=0, fail_creation=0, live_semaphores=0, critical_depth=0, cloud_calls=0, cloud_returns=0;
// Cleanup workers compare semaphore identities while the transport destructor clears them.
std::atomic<bool> fail_open_take{false};
std::atomic<PrepareSemaphore*> open_mutex{nullptr};
std::atomic<PrepareSemaphore*> state_mutex{nullptr};
std::atomic<PrepareSemaphore*> client_mutex{nullptr};
// WEBSOCKET_EVENT_DATA dispatch counts its takes of the state mutex on its own thread: the first
// is EventHandler's generation snapshot, the second HandleDataFrame's assembler acquisition.
thread_local unsigned data_dispatch_takes=0;
thread_local bool in_data_dispatch=false;
// The SDK lock the dispatching callback holds. The preemption hook stands for another task, which
// does not hold it, so the hook runs with it released.
thread_local std::unique_lock<std::recursive_mutex>* dispatch_sdk_lock=nullptr;
std::mutex event_lock;
// esp_websocket_client 1.8.0 without CONFIG_ESP_WS_CLIENT_SEPARATE_TX_LOCK has one recursive
// client->lock: its task dispatches every event while holding it, and a failing send_* dispatches
// ERROR and DISCONNECTED while holding it. The shared owner keeps it alive past destroy().
struct FakeClient {
    std::shared_ptr<std::recursive_mutex> sdk_lock=std::make_shared<std::recursive_mutex>();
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
std::vector<std::vector<uint8_t>> sent_binaries;
bool fail_next_send=false;
thread_local bool in_failing_send=false;
std::atomic<unsigned> failing_send_dispatches{0}, failing_send_dispatches_under_client_mutex{0};
std::vector<bool> priority_open_states;
std::vector<unsigned> cloud_returns_at_priority_reads;
[[noreturn]] void Fail(const char* message) { std::fprintf(stderr,"HOST_CONTRACT: %s\n",message); std::abort(); }
void Check(bool value,const char* message) { if(!value) Fail(message); }
SemaphoreHandle_t Create(bool recursive) {
    if(++creation==fail_creation) return nullptr;
    auto* value=new PrepareSemaphore; value->recursive=recursive; ++live_semaphores;
    // Construction order in RodakRealtimeVoiceTransport: mutex_, client_mutex_, open_mutex_.
    if(creation==1) state_mutex=value;
    if(creation==2) client_mutex=value;
    if(creation==3) open_mutex=value;
    return value;
}
// voice_ws_gc workers run on host threads. A suspended worker blocks until a waiter deletes it,
// and deletion joins the thread, as vTaskDeleteWithCaps() frees the stack only once the task is off
// every core. LwIP per-thread semaphores live in a TLS map keyed by host task identity.
struct WorkerExit {};
struct WorkerRecord {
    enum State { kCreated, kRunning, kSuspended } state=kCreated;
    bool deleted=false;
    std::thread thread;
};
std::mutex gc_lock;
std::condition_variable gc_changed;
std::map<void*,std::unique_ptr<WorkerRecord>> workers;
std::map<void*,sys_sem_t*> lwip_sems;
// Process exit deletes every task, including the main task whose inline cleanup registered one.
struct LwipSemsAtExit {
    ~LwipSemsAtExit() { for(auto& entry:lwip_sems) delete entry.second; lwip_sems.clear(); }
} lwip_sems_at_exit;
std::vector<prepare_host::GcEvent> gc_trace;
prepare_host::GcCounts gc_counts;
bool workers_released=false;
thread_local void* current_task=nullptr;
thread_local WorkerRecord* self_worker=nullptr;
std::atomic<unsigned> live_workers{0};
void Record(prepare_host::GcEvent::Kind kind,void* task) { gc_trace.push_back({kind,task}); }
void Dispatch(uintptr_t id,int32_t event,esp_websocket_event_data_t& data) {
    esp_event_handler_t handler=nullptr; void* arg=nullptr;
    std::shared_ptr<std::recursive_mutex> sdk_lock;
    {
        std::lock_guard<std::mutex> lock(socket_lock);
        auto found=clients.find(id);
        if(found==clients.end() || found->second.handler==nullptr) return;
        handler=found->second.handler; arg=found->second.arg; sdk_lock=found->second.sdk_lock;
    }
    std::unique_lock<std::recursive_mutex> held(*sdk_lock);
    if(in_failing_send) {
        failing_send_dispatches.fetch_add(1);
        PrepareSemaphore* sender=client_mutex.load();
        if(sender!=nullptr && sender->depth!=0) failing_send_dispatches_under_client_mutex.fetch_add(1);
    }
    data.client=reinterpret_cast<void*>(id);
    if(event!=WEBSOCKET_EVENT_DATA) { handler(arg,"WEBSOCKET_EVENTS",event,&data); return; }
    // A hook may re-enter Dispatch on this thread for another client's chunk.
    const bool outer=in_data_dispatch; const unsigned outer_takes=data_dispatch_takes;
    auto* outer_lock=dispatch_sdk_lock;
    in_data_dispatch=true; data_dispatch_takes=0; dispatch_sdk_lock=&held;
    handler(arg,"WEBSOCKET_EVENTS",event,&data);
    in_data_dispatch=outer; data_dispatch_takes=outer_takes; dispatch_sdk_lock=outer_lock;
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
    creation=0; fail_creation=fail; open_mutex=nullptr; fail_open_take=false; ClearTrace();
    std::lock_guard<std::mutex> lock(socket_lock);
    socket_mode=false; socket_options={}; clients.clear(); current_client=0; session_generation=0;
    sent_texts.clear(); sent_binaries.clear(); fail_next_send=false; before_frame_lock={};
    failing_send_dispatches=0; failing_send_dispatches_under_client_mutex=0; client_mutex=nullptr;
    std::lock_guard<std::mutex> gc(gc_lock);
    Check(workers.empty(),"previous cleanup worker still alive");
    for(auto& entry:lwip_sems) delete entry.second;
    lwip_sems.clear(); gc_trace.clear(); gc_counts={}; workers_released=false;
    during_worker_stop={}; before_sem_free={}; state_mutex=nullptr;
}
std::function<void()> during_worker_stop;
std::function<void()> before_sem_free;
void* MainTask() { return reinterpret_cast<void*>(1); }
void* CurrentTask() { return current_task!=nullptr ? current_task : MainTask(); }
TaskIdentity::TaskIdentity(void* task) : previous_(current_task) { current_task=task; }
TaskIdentity::~TaskIdentity() { current_task=previous_; }
void ReleaseWorkers() {
    std::lock_guard<std::mutex> gc(gc_lock); workers_released=true; gc_changed.notify_all();
}
unsigned LiveWorkers() { std::lock_guard<std::mutex> gc(gc_lock); return static_cast<unsigned>(workers.size()); }
std::vector<GcEvent> GcTrace() { std::lock_guard<std::mutex> gc(gc_lock); return gc_trace; }
std::vector<GcEvent> GcTraceOf(void* task) {
    std::lock_guard<std::mutex> gc(gc_lock); std::vector<GcEvent> result;
    for(const auto& event:gc_trace) if(event.task==task) result.push_back(event);
    return result;
}
GcCounts Gc() { std::lock_guard<std::mutex> gc(gc_lock); return gc_counts; }
bool SemRegistered(void* task) { std::lock_guard<std::mutex> gc(gc_lock); return lwip_sems.count(task)!=0; }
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
// Declared by the tests that use them.
std::vector<std::vector<uint8_t>> SentBinaries() { std::lock_guard<std::mutex> lock(socket_lock); return sent_binaries; }
void FailNextSend() { std::lock_guard<std::mutex> lock(socket_lock); fail_next_send=true; }
unsigned FailingSendDispatches() { return failing_send_dispatches.load(); }
unsigned FailingSendDispatchesUnderClientMutex() { return failing_send_dispatches_under_client_mutex.load(); }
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
bool OpenHeld() { PrepareSemaphore* value=open_mutex.load(); return value && value->depth!=0; }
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
TaskHandle_t xTaskGetCurrentTaskHandle() { return prepare_host::CurrentTask(); }
// Same counter as host_sdk.h, so AdvanceTimeMs() still moves the transport's clock.
int64_t prepare_host_clock_us() { return std::atomic_ref<int64_t>(fake_clock_us).fetch_add(1)+1; }
void prepare_host_task_delay(unsigned) {
    Check(self_worker==nullptr,"cleanup worker waits for itself");
    // Cloud polling loops stay as fast as host_sdk.h's no-op while no worker can make progress.
    if(live_workers.load()!=0) std::this_thread::sleep_for(std::chrono::microseconds(50));
}
extern "C" sys_sem_t* sys_thread_sem_init(void) {
    void* task=prepare_host::CurrentTask();
    auto* sem=new sys_sem_t{};
    std::lock_guard<std::mutex> gc(gc_lock);
    Check(lwip_sems.count(task)==0,"LwIP semaphore registered twice");
    lwip_sems[task]=sem; ++gc_counts.sem_inits; Record(prepare_host::GcEvent::kSemInit,task);
    return sem;
}
extern "C" sys_sem_t* sys_thread_sem_get(void) {
    {
        std::lock_guard<std::mutex> gc(gc_lock);
        auto found=lwip_sems.find(prepare_host::CurrentTask());
        if(found!=lwip_sems.end()) return found->second;
    }
    return sys_thread_sem_init();
}
extern "C" void sys_thread_sem_deinit(void) {
    void* task=prepare_host::CurrentTask();
    std::function<void()> hook;
    {
        std::lock_guard<std::mutex> gc(gc_lock);
        ++gc_counts.sem_deinit_calls; hook=std::move(prepare_host::before_sem_free); prepare_host::before_sem_free={};
    }
    if(hook) hook();
    std::lock_guard<std::mutex> gc(gc_lock);
    auto found=lwip_sems.find(task);
    if(found==lwip_sems.end()) return;
    delete found->second; lwip_sems.erase(found);
    ++gc_counts.sem_frees; Record(prepare_host::GcEvent::kSemFree,task);
}
namespace {
bool SocketMode() { std::lock_guard<std::mutex> lock(socket_lock); return socket_mode; }
}
int eTaskGetState(TaskHandle_t handle) {
    std::lock_guard<std::mutex> gc(gc_lock);
    auto found=workers.find(handle);
    if(found==workers.end()) Fail("Prepare must not query a cleanup worker");
    return found->second->state==WorkerRecord::kSuspended ? eSuspended : eRunning;
}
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
    if(value==open_mutex.load() && fail_open_take.exchange(false)) return pdFALSE;
    if(in_data_dispatch && value==state_mutex.load() && ++data_dispatch_takes==2 &&
       prepare_host::before_frame_lock) {
        auto hook=std::move(prepare_host::before_frame_lock); prepare_host::before_frame_lock={};
        const bool outer=in_data_dispatch; in_data_dispatch=false;
        auto* held=dispatch_sdk_lock; dispatch_sdk_lock=nullptr;
        if(held!=nullptr) held->unlock();
        hook();
        if(held!=nullptr) held->lock();
        in_data_dispatch=outer; dispatch_sdk_lock=held;
    }
    Check(value!=nullptr,"null semaphore take");
    value->lock.lock();
    Check(value->recursive || value->depth==0,"unexpected semaphore contention"); ++value->depth;
    if(self_worker!=nullptr && value==state_mutex) {
        std::lock_guard<std::mutex> gc(gc_lock); Record(prepare_host::GcEvent::kMutexTake,current_task);
    }
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t value) {
    Check(value && value->depth,"unheld semaphore give"); --value->depth; value->lock.unlock(); return pdTRUE;
}
BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t v,TickType_t t) { Check(v && v->recursive,"not recursive");return xSemaphoreTake(v,t); }
BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t v) { return xSemaphoreGive(v); }
void vSemaphoreDelete(SemaphoreHandle_t value) {
    Check(value && value->depth==0,"delete held semaphore"); for(auto* tracked:{&open_mutex,&state_mutex,&client_mutex}) { PrepareSemaphore* expected=value; tracked->compare_exchange_strong(expected,nullptr); }
    delete value;--live_semaphores;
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
BaseType_t xTaskCreateWithCaps(TaskFunction_t entry,const char* name,unsigned,void* arg,UBaseType_t,
                               TaskHandle_t* handle,UBaseType_t caps) {
    prepare_host::SocketOptions options;
    {
        std::lock_guard<std::mutex> lock(socket_lock);
        if(!socket_mode) Fail("Prepare must not create a websocket worker");
        options=socket_options;
    }
    if(options.worker==prepare_host::Worker::kFail) return pdFAIL;
    Check(name && std::strcmp(name,"voice_ws_gc")==0 && (caps & MALLOC_CAP_SPIRAM),"unexpected cleanup worker");
    Check(handle!=nullptr && !(options.worker_gated && options.worker_finishes_first),"invalid worker options");
    std::unique_lock<std::mutex> gc(gc_lock);
    auto owned=std::make_unique<WorkerRecord>();
    WorkerRecord* record=owned.get();
    void* task=record;
    *handle=task;
    workers[task]=std::move(owned);
    ++gc_counts.created; live_workers.fetch_add(1);
    const bool gated=options.worker_gated;
    record->thread=std::thread([record,task,entry,arg,gated] {
        current_task=task; self_worker=record;
        {
            std::unique_lock<std::mutex> lock(gc_lock);
            gc_changed.wait(lock,[gated] { return !gated || workers_released; });
            record->state=WorkerRecord::kRunning;
        }
        try { entry(arg); } catch(const WorkerExit&) {}
    });
    if(options.worker_finishes_first) {
        gc_changed.wait(gc,[record] { return record->state==WorkerRecord::kSuspended; });
    }
    return pdPASS;
}
void vTaskSuspend(TaskHandle_t handle) {
    Check(handle==nullptr && self_worker!=nullptr,"only a cleanup worker suspends itself");
    {
        std::unique_lock<std::mutex> gc(gc_lock);
        Record(prepare_host::GcEvent::kSuspend,current_task);
        self_worker->state=WorkerRecord::kSuspended;
        gc_changed.notify_all();
        WorkerRecord* record=self_worker;
        gc_changed.wait(gc,[record] { return record->deleted; });
    }
    throw WorkerExit{};
}
void vTaskDeleteWithCaps(TaskHandle_t handle) {
    std::unique_lock<std::mutex> gc(gc_lock);
    Check(handle!=prepare_host::CurrentTask(),"cleanup worker deletes itself");
    auto found=workers.find(handle);
    Check(found!=workers.end(),"delete of an unknown or already deleted task");
    WorkerRecord* record=found->second.get();
    Check(record->state==WorkerRecord::kSuspended,"delete of a cleanup worker that has not suspended");
    record->deleted=true;
    gc_changed.notify_all();
    gc.unlock();
    record->thread.join();
    gc.lock();
    // FreeRTOS TLS deletion callbacks free what the task left registered.
    auto sem=lwip_sems.find(handle);
    if(sem!=lwip_sems.end()) { delete sem->second; lwip_sems.erase(sem); ++gc_counts.freed_by_delete; }
    Record(prepare_host::GcEvent::kDelete,handle);
    ++gc_counts.deleted;
    workers.erase(found);
    live_workers.fetch_sub(1);
}
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t handle) {
    Check(handle==nullptr && self_worker!=nullptr,"Prepare must not query stack watermark");
    return 1024;
}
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
    bool lwip=false;
    {
        std::lock_guard<std::mutex> lock(socket_lock);
        if(!socket_mode) Fail("unexpected websocket stop");
        auto& client=Client(handle); client.started=false; client.connected=false;
        lwip=socket_options.cleanup_uses_lwip;
    }
    // Closing the TLS socket goes through LwIP's netconn API on the calling task.
    if(lwip) Check(LWIP_NETCONN_THREAD_SEM_GET()!=nullptr,"LwIP semaphore");
    if(self_worker!=nullptr) {
        std::function<void()> hook;
        {
            std::lock_guard<std::mutex> gc(gc_lock);
            hook=std::move(prepare_host::during_worker_stop); prepare_host::during_worker_stop={};
        }
        if(hook) hook();
    }
    return ESP_OK;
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
namespace {
// send_with_exact_opcode(): a write failure reports ERROR, then aborts the connection, which with
// auto-reconnect disabled reports DISCONNECTED, all on the sender with client->lock held.
int Send(esp_websocket_client_handle_t handle,const char* data,int length,bool binary) {
    std::shared_ptr<std::recursive_mutex> sdk_lock;
    bool fail=false;
    {
        std::lock_guard<std::mutex> lock(socket_lock);
        if(!socket_mode) Fail("unexpected websocket send");
        auto& client=Client(handle);
        sdk_lock=client.sdk_lock; fail=fail_next_send; fail_next_send=false;
    }
    std::lock_guard<std::recursive_mutex> held(*sdk_lock);
    std::unique_lock<std::mutex> lock(socket_lock);
    auto& client=Client(handle);
    if(!fail) {
        if(binary) {
            sent_binaries.emplace_back(reinterpret_cast<const uint8_t*>(data),reinterpret_cast<const uint8_t*>(data)+length);
            return length;
        }
        const std::string message(data,static_cast<size_t>(length));
        sent_texts.push_back(message);
        const auto key=message.find("\"generation\":");
        if(message.find("\"session.open\"")!=std::string::npos && key!=std::string::npos) {
            session_generation=static_cast<uint32_t>(std::strtoul(message.c_str()+key+13,nullptr,10));
            client.generation=session_generation;
            client.open_sent=true;
        }
        return length;
    }
    client.connected=false; client.started=false;
    lock.unlock();
    const uintptr_t id=reinterpret_cast<uintptr_t>(handle);
    in_failing_send=true;
    esp_websocket_event_data_t error; Dispatch(id,WEBSOCKET_EVENT_ERROR,error);
    esp_websocket_event_data_t disconnected; Dispatch(id,WEBSOCKET_EVENT_DISCONNECTED,disconnected);
    in_failing_send=false;
    return -1;
}
}
int esp_websocket_client_send_bin(esp_websocket_client_handle_t handle,const char* data,int length,TickType_t) {
    return Send(handle,data,length,true);
}
int esp_websocket_client_send_text(esp_websocket_client_handle_t handle,const char* text,int length,TickType_t) {
    return Send(handle,text,length,false);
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
