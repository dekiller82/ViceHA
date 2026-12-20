// A small MQTT 3.1.1 client that never blocks: everything is done in poll(), called from the game's script fiber
// a few times a second. QoS 0 publishes, a few subscriptions, a last will, keep-alive pings and reconnecting with a
// growing pause. The only thread is a short one that looks up a host name (see Resolver in mqtt.cpp).
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mqtt {

struct Options {
    std::string host;
    uint16_t port = 1883;
    std::string username, password;
    std::string clientId;
    std::string willTopic, willPayload;  // published (retained) by the broker when we vanish
    uint16_t keepAliveSeconds = 30;
};

enum class Status { Idle, Resolving, Connecting, WaitingForAck, Connected, Waiting };

class Client {
public:
    ~Client();
    void configure(const Options& o);
    // Moves the connection along; never waits. now: milliseconds (GetTickCount64).
    void poll(uint64_t now);
    // Queued; sent from poll(). Dropped (false) when not connected.
    bool publish(const std::string& topic, const std::string& payload, bool retain);
    // Added to the topics asked for, again after every (re)connect.
    void subscribe(const std::string& topic) {
        for (const auto& t : subTopics_)
            if (t == topic) return;
        subTopics_.push_back(topic);
    }
    // Ends the session without the last will: publish an "offline" first if wanted.
    void disconnect();
    // Drops the connection and starts again now (the debug menu's Reconnect).
    void reconnect();
    Status status() const { return status_; }
    bool connected() const { return status_ == Status::Connected; }
    std::string lastError() const { return error_; }

    std::function<void()> onConnected;
    std::function<void(const std::string& why)> onLost;
    std::function<void(const std::string& topic, const std::string& payload)> onMessage;

private:
    void startConnect(uint64_t now);
    void fail(const std::string& why, uint64_t now);
    void closeSocket();
    bool flush();
    bool readIncoming(uint64_t now);
    void handlePacket(uint8_t type, const std::string& body);
    void queuePacket(uint8_t header, const std::string& body);

    Options opt_;
    bool configured_ = false, wsa_ = false;
    Status status_ = Status::Idle;
    SOCKET sock_ = INVALID_SOCKET;
    std::string out_, in_;
    std::vector<std::string> subTopics_;
    std::string error_;
    uint64_t nextAttempt_ = 0, lastSent_ = 0, lastHeard_ = 0, lastPing_ = 0, stateSince_ = 0;
    uint32_t backoffMs_ = 2000;
    uint16_t packetId_ = 1;
    sockaddr_storage addr_{};
    int addrLen_ = 0;
};

const char* statusName(Status s);

}  // namespace mqtt
