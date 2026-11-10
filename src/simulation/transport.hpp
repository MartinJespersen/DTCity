#pragma once

#include "base/base_inc.hpp"
#include "async/async_websocket.hpp"
#include "simulation_network_download.hpp"
#include "simulation/messages.hpp"
#include "simulation/protocol.hpp"

namespace simulation
{

class Transport
{
  private:
    // Created, used, and destroyed on the simulator's owner thread.

    std::vector<std::string> msg_send_queue;
    async::WebsocketConnection connection = {};
    U64 expected_request_id = 0;
    U64 wire_request_id = 0;
    async::AsyncTaskStatus<SimulationNetworkLoadTask>* network_load_task = {};
    U64 setup_generation = 0;
    std::string selected_scenario;
    std::string network_revision;
    bool request_started = false;
    bool history_pending = false;

  public:
    enum class SetupState : U32 { None, Loading, Ready, Failed };
    SetupState setup_state = {};
    B32 connected = false;
    enum class UpdateType : U32
    {
        None = 0,
        Metadata = (1 << 0),
        Events = (1 << 2),
        Network = (1 << 3),
        SetupFailure = (1 << 4),
        StreamError = (1 << 5)
    };
    ENABLE_BITMASK(UpdateType);

    struct StreamUpdate
    {
        UpdateType update_type;
        SimulationMetadata metadata;
        Buffer<SimulationEvent> events;
        std::shared_ptr<const Network> network;
        String8 error;
        String8 scenario;
        String8 network_revision;
        U64 request_id;
        U64 setup_generation;
        B32 replay_from_start;
    };

    Transport() = default;
    ~Transport();
    Transport(const Transport&) = delete;
    Transport&
    operator=(const Transport&) = delete;

    void
    setup(async::ThreadPool* pool, String8 scenario,
          String8 server_url = S("http://127.0.0.1:8080")) noexcept;
    SimulationError
    connect(String8 websocket_url = S("ws://127.0.0.1:8080/ws"));
    void
    disconnect();
    void
    server_update_send(const ServerUpdate& update, U64 request_id);
    Transport::StreamUpdate
    update(Arena* arena);
    void
    metadata_request();

  private:
    void
    _network_load_retire() noexcept;
    SimulationError
    _update(Arena* arena, StreamUpdate* out_stream_update);
};
g_internal void
_simulation_message_push(std::vector<std::string>* queue, String8 message);
g_internal void
_simulation_message_push(std::vector<std::string>* queue, String8List* parts, StringJoin* join);
} // namespace simulation
