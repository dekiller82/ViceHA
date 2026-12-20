#include "mqtt.h"

#include <atomic>
#include <memory>

#pragma comment(lib, "ws2_32.lib")

namespace mqtt {
namespace {

// ---- host name lookup -----------------------------------------------------------------------------------------------
// getaddrinfo can take seconds (homeassistant.local goes through mDNS), so it runs on a thread of its own. That thread
// holds a reference to this module and gives it back with FreeLibraryAndExitThread, so a plugin reload (Insert) while
// it runs can't unload the code under it. An IP address is used directly, without the thread.
struct Lookup {
    std::string host, port;
    std::atomic<int> done{0};  // 0 running, 1 found, 2 failed
    sockaddr_storage addr{};
    int len = 0;
    int error = 0;
};

struct LookupStart {
    std::shared_ptr<Lookup> job;
    HMODULE self;
};

DWORD WINAPI lookupThread(void* p) {
    auto* start = static_cast<LookupStart*>(p);
    HMODULE self = start->self;
    {
        std::shared_ptr<Lookup> job = std::move(start->job);
        delete start;
        addrinfo hints{};
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        addrinfo* res = nullptr;
        hints.ai_family = AF_INET;  // the broker usually listens on IPv4; .local names often answer IPv6 link-local first
        int rc = getaddrinfo(job->host.c_str(), job->port.c_str(), &hints, &res);
        if (rc != 0 || !res) {
            hints.ai_family = AF_UNSPEC;
            rc = getaddrinfo(job->host.c_str(), job->port.c_str(), &hints, &res);
        }
        if (rc == 0 && res && res->ai_addrlen <= sizeof job->addr) {
            memcpy(&job->addr, res->ai_addr, res->ai_addrlen);
            job->len = int(res->ai_addrlen);
            job->done = 1;
        } else {
            job->error = rc;
            job->done = 2;
        }
        if (res) freeaddrinfo(res);
    }
    FreeLibraryAndExitThread(self, 0);
}

std::shared_ptr<Lookup> g_lookup;  // the one running or finished, for the client that asked

bool startLookup(const std::string& host, uint16_t port) {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&lookupThread), &self))
        return false;
    g_lookup = std::make_shared<Lookup>();
    g_lookup->host = host;
    g_lookup->port = std::to_string(port);
    auto* start = new LookupStart{g_lookup, self};
    HANDLE t = CreateThread(nullptr, 64 * 1024, lookupThread, start, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!t) {
        delete start;
        FreeLibrary(self);
        g_lookup.reset();
        return false;
    }
    CloseHandle(t);
    return true;
}

// ---- packet pieces --------------------------------------------------------------------------------------------------
void putU16(std::string& s, uint16_t v) {
    s += char(v >> 8);
    s += char(v & 0xFF);
}
void putStr(std::string& s, const std::string& v) {
    putU16(s, uint16_t(v.size()));
    s += v;
}
std::string remainingLength(size_t n) {
    std::string s;
    do {
        uint8_t b = n % 128;
        n /= 128;
        if (n) b |= 0x80;
        s += char(b);
    } while (n);
    return s;
}

constexpr size_t kMaxQueued = 256 * 1024;  // past this the broker isn't reading: start over
constexpr size_t kMaxIncoming = 64 * 1024;

}  // namespace

const char* statusName(Status s) {
    switch (s) {
    case Status::Idle: return "idle";
    case Status::Resolving: return "looking up the broker";
    case Status::Connecting: return "connecting";
    case Status::WaitingForAck: return "logging in";
    case Status::Connected: return "connected";
    case Status::Waiting: return "waiting to retry";
    }
    return "?";
}

Client::~Client() {
    closeSocket();
    if (wsa_) WSACleanup();
}

void Client::configure(const Options& o) {
    opt_ = o;
    configured_ = !o.host.empty();
    closeSocket();
    status_ = Status::Idle;
    nextAttempt_ = 0;
    backoffMs_ = 2000;
}

void Client::closeSocket() {
    if (sock_ != INVALID_SOCKET) {
        closesocket(sock_);
        sock_ = INVALID_SOCKET;
    }
    out_.clear();
    in_.clear();
}

void Client::fail(const std::string& why, uint64_t now) {
    const bool was = status_ == Status::Connected;
    closeSocket();
    error_ = why;
    status_ = Status::Waiting;
    nextAttempt_ = now + backoffMs_;
    backoffMs_ = backoffMs_ < 30000 ? backoffMs_ * 2 : 30000;
    if (onLost) onLost(was ? "connection lost: " + why : why);
}

void Client::queuePacket(uint8_t header, const std::string& body) {
    out_ += char(header);
    out_ += remainingLength(body.size());
    out_ += body;
}

void Client::startConnect(uint64_t now) {
    if (!wsa_) {
        WSADATA d;
        if (WSAStartup(MAKEWORD(2, 2), &d) != 0) return fail("Winsock didn't start", now);
        wsa_ = true;
    }
    // An address given as numbers needs no lookup.
    sockaddr_in v4{};
    sockaddr_in6 v6{};
    if (inet_pton(AF_INET, opt_.host.c_str(), &v4.sin_addr) == 1) {
        v4.sin_family = AF_INET;
        v4.sin_port = htons(opt_.port);
        memcpy(&addr_, &v4, sizeof v4);
        addrLen_ = sizeof v4;
    } else if (inet_pton(AF_INET6, opt_.host.c_str(), &v6.sin6_addr) == 1) {
        v6.sin6_family = AF_INET6;
        v6.sin6_port = htons(opt_.port);
        memcpy(&addr_, &v6, sizeof v6);
        addrLen_ = sizeof v6;
    } else if (addrLen_ == 0) {
        // Looked up once per game session (and again only after it failed).
        if (!g_lookup || g_lookup->host != opt_.host) {
            if (!startLookup(opt_.host, opt_.port)) return fail("couldn't start the host name lookup", now);
        }
        status_ = Status::Resolving;
        stateSince_ = now;
        return;
    }

    sock_ = socket(addr_.ss_family, SOCK_STREAM, IPPROTO_TCP);
    if (sock_ == INVALID_SOCKET) return fail("no socket", now);
    u_long nb = 1;
    ioctlsocket(sock_, FIONBIO, &nb);
    BOOL nodelay = TRUE;
    setsockopt(sock_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof nodelay);
    const int rc = connect(sock_, reinterpret_cast<sockaddr*>(&addr_), addrLen_);
    if (rc != 0 && WSAGetLastError() != WSAEWOULDBLOCK) return fail("connect refused right away", now);
    status_ = Status::Connecting;
    stateSince_ = now;
}

void Client::poll(uint64_t now) {
    if (!configured_) return;
    switch (status_) {
    case Status::Idle:
        startConnect(now);
        return;
    case Status::Waiting:
        if (now >= nextAttempt_) startConnect(now);
        return;
    case Status::Resolving: {
        const int d = g_lookup ? g_lookup->done.load() : 2;
        if (d == 1) {
            addr_ = g_lookup->addr;
            addrLen_ = g_lookup->len;
            startConnect(now);
        } else if (d == 2) {
            const int code = g_lookup ? g_lookup->error : 0;
            g_lookup.reset();
            fail("can't find host '" + opt_.host + "' (lookup error " + std::to_string(code) + ")", now);
        }
        return;
    }
    case Status::Connecting: {
        fd_set w, e;
        FD_ZERO(&w);
        FD_ZERO(&e);
        FD_SET(sock_, &w);
        FD_SET(sock_, &e);
        timeval zero{0, 0};
        if (select(0, nullptr, &w, &e, &zero) > 0) {
            int err = 0, len = sizeof err;
            getsockopt(sock_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
            if (FD_ISSET(sock_, &e) || err != 0) {
                addrLen_ = 0;  // look the name up again next time: the address may have changed
                g_lookup.reset();
                return fail("can't reach " + opt_.host + ":" + std::to_string(opt_.port) + " (error " +
                                std::to_string(err) + ")",
                            now);
            }
            // CONNECT: clean session, last will (retained), user name and password if given.
            std::string b;
            putStr(b, "MQTT");
            b += char(4);  // 3.1.1
            uint8_t flags = 0x02;
            if (!opt_.willTopic.empty()) flags |= 0x04 | 0x20;  // will, will retain, QoS 0
            if (!opt_.username.empty()) flags |= 0x80;
            if (!opt_.password.empty()) flags |= 0x40;
            b += char(flags);
            putU16(b, opt_.keepAliveSeconds);
            putStr(b, opt_.clientId);
            if (!opt_.willTopic.empty()) {
                putStr(b, opt_.willTopic);
                putStr(b, opt_.willPayload);
            }
            if (!opt_.username.empty()) putStr(b, opt_.username);
            if (!opt_.password.empty()) putStr(b, opt_.password);
            queuePacket(0x10, b);
            status_ = Status::WaitingForAck;
            stateSince_ = lastHeard_ = lastSent_ = lastPing_ = now;
        } else if (now - stateSince_ > 5000) {
            return fail("no answer from " + opt_.host + ":" + std::to_string(opt_.port) + " in 5 s", now);
        }
        return;
    }
    case Status::WaitingForAck:
    case Status::Connected:
        break;
    }

    if (!flush()) return fail("send failed", now);
    if (!readIncoming(now)) return;
    if (status_ == Status::WaitingForAck && now - stateSince_ > 5000) return fail("the broker didn't answer the login", now);
    if (status_ == Status::Connected) {
        // Ping when we've sent nothing for half the keep-alive (the broker wants to hear from us), and also when we've
        // heard nothing for that long: our QoS 0 publishes get no answer, so while the game sends updates all the
        // time the broker's PINGRESP is the only way to know the connection still works.
        const uint64_t half = opt_.keepAliveSeconds * 500ull;
        if (now - lastSent_ > half || (now - lastHeard_ > half && now - lastPing_ > half)) {
            queuePacket(0xC0, {});  // PINGREQ
            lastSent_ = lastPing_ = now;
            flush();
        }
        if (now - lastHeard_ > opt_.keepAliveSeconds * 1500ull) return fail("the broker stopped answering", now);
    }
}

bool Client::flush() {
    while (!out_.empty()) {
        const int n = send(sock_, out_.data(), int(out_.size() > 65536 ? 65536 : out_.size()), 0);
        if (n > 0) {
            out_.erase(0, size_t(n));
            continue;
        }
        if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) break;
        return false;
    }
    return out_.size() <= kMaxQueued;
}

bool Client::readIncoming(uint64_t now) {
    char buf[4096];
    for (;;) {
        const int n = recv(sock_, buf, sizeof buf, 0);
        if (n > 0) {
            in_.append(buf, size_t(n));
            lastHeard_ = now;
            if (in_.size() > kMaxIncoming) {
                fail("too much incoming data", now);
                return false;
            }
            continue;
        }
        if (n == 0) {
            fail(status_ == Status::WaitingForAck ? "the broker closed the connection during login" : "the broker closed the connection", now);
            return false;
        }
        if (WSAGetLastError() == WSAEWOULDBLOCK) break;
        fail("receive failed", now);
        return false;
    }
    // Whole packets only.
    for (;;) {
        if (in_.size() < 2) break;
        size_t len = 0, mult = 1, i = 1;
        bool complete = false;
        for (; i < in_.size() && i <= 4; ++i) {
            const uint8_t b = uint8_t(in_[i]);
            len += (b & 0x7F) * mult;
            mult *= 128;
            if (!(b & 0x80)) {
                complete = true;
                ++i;
                break;
            }
        }
        if (!complete || in_.size() < i + len) break;
        const uint8_t type = uint8_t(in_[0]);
        const std::string body = in_.substr(i, len);
        in_.erase(0, i + len);
        handlePacket(type, body);
        if (status_ != Status::WaitingForAck && status_ != Status::Connected) return false;
    }
    return true;
}

void Client::handlePacket(uint8_t type, const std::string& body) {
    const uint64_t now = GetTickCount64();
    switch (type >> 4) {
    case 2: {  // CONNACK
        const int code = body.size() >= 2 ? uint8_t(body[1]) : 255;
        if (code != 0) {
            static const char* why[] = {"", "protocol version refused", "client id refused", "broker unavailable",
                                        "wrong user name or password", "not authorised"};
            fail(std::string("login refused: ") + (code <= 5 ? why[code] : "unknown reason"), now);
            backoffMs_ = 30000;  // a wrong password won't fix itself in two seconds
            return;
        }
        status_ = Status::Connected;
        backoffMs_ = 2000;
        error_.clear();
        if (!subTopics_.empty()) {  // one SUBSCRIBE for all of them
            std::string b;
            putU16(b, packetId_++);
            if (!packetId_) packetId_ = 1;
            for (const auto& t : subTopics_) {
                putStr(b, t);
                b += char(0);  // QoS 0
            }
            queuePacket(0x82, b);
        }
        if (onConnected) onConnected();
        flush();
        return;
    }
    case 3: {  // PUBLISH (QoS 0 only: that's all we subscribe with)
        if (body.size() < 2) return;
        const size_t tl = (size_t(uint8_t(body[0])) << 8) | uint8_t(body[1]);
        if (body.size() < 2 + tl) return;
        size_t at = 2 + tl;
        if (((type >> 1) & 3) != 0) at += 2;  // a packet id, if the broker sent it with a higher QoS anyway
        if (at > body.size()) return;
        if (onMessage) onMessage(body.substr(2, tl), body.substr(at));
        return;
    }
    default:  // SUBACK, PINGRESP: nothing to do
        return;
    }
}

bool Client::publish(const std::string& topic, const std::string& payload, bool retain) {
    if (status_ != Status::Connected) return false;
    std::string b;
    putStr(b, topic);
    b += payload;
    queuePacket(uint8_t(0x30 | (retain ? 1 : 0)), b);
    lastSent_ = GetTickCount64();
    return true;
}

void Client::reconnect() {
    if (!configured_) return;
    closeSocket();
    status_ = Status::Idle;
    backoffMs_ = 2000;
    addrLen_ = 0;  // look the name up again
    g_lookup.reset();
}

void Client::disconnect() {
    if (status_ == Status::Connected) {
        queuePacket(0xE0, {});
        // One try, without waiting: the socket may take it or not.
        flush();
    }
    closeSocket();
    status_ = Status::Idle;
    configured_ = false;
}

}  // namespace mqtt
