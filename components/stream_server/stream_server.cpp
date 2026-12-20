#include "stream_server.h"

#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/core/util.h"
#include "esphome/core/version.h"

#include "esphome/components/network/util.h"
#include "esphome/components/socket/socket.h"

#include <cerrno>
#include <cstring>

static const char *TAG = "stream_server";

using namespace esphome;

/// Parse a dotted-quad IPv4 address into network byte order. Returns false if it is not a valid address.
/// Done by hand so it does not depend on inet_pton(), which is not declared by every socket implementation.
static bool parse_ipv4(const std::string &address, uint32_t *out) {
    uint32_t result = 0;
    size_t start = 0;
    for (int part = 0; part < 4; part++) {
        size_t end = part == 3 ? address.size() : address.find('.', start);
        if (end == std::string::npos || end <= start || end - start > 3)
            return false;
        uint32_t value = 0;
        for (size_t i = start; i < end; i++) {
            if (address[i] < '0' || address[i] > '9')
                return false;
            value = value * 10 + (address[i] - '0');
        }
        if (value > 255)
            return false;
        result = (result << 8) | value;
        start = end + 1;
    }
    *out = htonl(result);
    return true;
}

/// Extract the IPv4 address of a peer from the sockaddr returned by accept(), in network byte order.
/// Handles AF_INET and, on dual-stack sockets, IPv4-mapped AF_INET6 peers (::ffff:a.b.c.d).
static bool sockaddr_ipv4(const struct sockaddr *addr, uint32_t *out) {
    if (addr->sa_family == AF_INET) {
        *out = reinterpret_cast<const struct sockaddr_in *>(addr)->sin_addr.s_addr;
        return true;
    }
#if (defined(LWIP_IPV6) && LWIP_IPV6) || (defined(USE_NETWORK_IPV6) && USE_NETWORK_IPV6)
    if (addr->sa_family == AF_INET6) {
        const uint8_t *bytes =
            reinterpret_cast<const uint8_t *>(&reinterpret_cast<const struct sockaddr_in6 *>(addr)->sin6_addr);
        static const uint8_t V4_MAPPED_PREFIX[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
        if (memcmp(bytes, V4_MAPPED_PREFIX, sizeof(V4_MAPPED_PREFIX)) == 0) {
            memcpy(out, bytes + sizeof(V4_MAPPED_PREFIX), sizeof(*out));
            return true;
        }
    }
#endif
    return false;
}

void StreamServerComponent::setup() {
    ESP_LOGCONFIG(TAG, "Setting up stream server...");

    // The make_unique() wrapper doesn't like arrays, so initialize the unique_ptr directly.
    this->buf_ = std::unique_ptr<uint8_t[]>{new uint8_t[this->buf_size_]};

    // Parse the allowed client addresses once. Invalid entries are dropped, which fails closed:
    // a client can only be admitted by matching a parsed entry.
    this->allowed_clients_.clear();
    for (const std::string &client : this->allowed_client_strings_) {
        uint32_t ipv4;
        if (parse_ipv4(client, &ipv4)) {
            this->allowed_clients_.push_back(ipv4);
        } else {
            ESP_LOGE(TAG, "Invalid allowed_clients address: %s", client.c_str());
        }
    }

    struct sockaddr_storage bind_addr {};
    socklen_t bind_addrlen = 0;
    if (!this->bind_address_.empty()) {
        // Listen only on one local address, e.g. the address of a VPN interface.
        uint32_t bind_ipv4;
        if (!parse_ipv4(this->bind_address_, &bind_ipv4)) {
            ESP_LOGE(TAG, "Invalid bind_address: %s", this->bind_address_.c_str());
            this->mark_failed();
            return;
        }
        auto *addr4 = reinterpret_cast<struct sockaddr_in *>(&bind_addr);
        addr4->sin_family = AF_INET;
        addr4->sin_addr.s_addr = bind_ipv4;
        addr4->sin_port = htons(this->port_);
        bind_addrlen = sizeof(struct sockaddr_in);
    } else {
#if ESPHOME_VERSION_CODE >= VERSION_CODE(2023, 4, 0)
        bind_addrlen = socket::set_sockaddr_any(reinterpret_cast<struct sockaddr *>(&bind_addr), sizeof(bind_addr), this->port_);
#else
        bind_addrlen = socket::set_sockaddr_any(reinterpret_cast<struct sockaddr *>(&bind_addr), sizeof(bind_addr), htons(this->port_));
#endif
    }

#if ESPHOME_VERSION_CODE >= VERSION_CODE(2026, 3, 0)    
    this->socket_ = socket::socket_ip_loop_monitored(SOCK_STREAM, PF_INET).release();    
#else
    this->socket_ = socket::socket_ip(SOCK_STREAM, PF_INET);
#endif 
      
    this->socket_->setblocking(false);
    int err = this->socket_->bind(reinterpret_cast<struct sockaddr *>(&bind_addr), bind_addrlen);
    if (err == 0)
        err = this->socket_->listen(8);
    if (err != 0 && !this->bind_address_.empty()) {
        // Most likely the address is not assigned to any local interface. Fail instead of silently
        // not listening, and drop the socket so loop() does not use it.
        ESP_LOGE(TAG, "Failed to listen on %s:%u (err=%d, errno=%d)", this->bind_address_.c_str(), this->port_, err, errno);
#if ESPHOME_VERSION_CODE >= VERSION_CODE(2026, 3, 0)
        delete this->socket_;
#endif
        this->socket_ = nullptr;
        this->mark_failed();
        return;
    }

    this->publish_sensor();
}

void StreamServerComponent::loop() {
    if (this->socket_ == nullptr)
        return;
    this->accept();
    this->read();
    this->flush();
    this->write();
    this->cleanup();
}

void StreamServerComponent::dump_config() {
    ESP_LOGCONFIG(TAG, "Stream Server:");
    if (!this->bind_address_.empty()) {
        ESP_LOGCONFIG(TAG, "  Address: %s:%u", this->bind_address_.c_str(), this->port_);
    } else {
#if ESPHOME_VERSION_CODE >= VERSION_CODE(2025, 11, 0)
        ESP_LOGCONFIG(TAG, "  Address: %s:%u", esphome::network::get_use_address(), this->port_);
#else
        ESP_LOGCONFIG(TAG, "  Address: %s:%u", esphome::network::get_use_address().c_str(), this->port_);
#endif
    }
    if (!this->allowed_client_strings_.empty()) {
        ESP_LOGCONFIG(TAG, "  Allowed clients:");
        for (const std::string &client : this->allowed_client_strings_) {
            ESP_LOGCONFIG(TAG, "    %s", client.c_str());
        }
    }
#ifdef USE_BINARY_SENSOR
    LOG_BINARY_SENSOR("  ", "Connected:", this->connected_sensor_);
#endif
#ifdef USE_SENSOR
    LOG_SENSOR("  ", "Connection count:", this->connection_count_sensor_);
#endif
}

void StreamServerComponent::on_shutdown() {
#if ESPHOME_VERSION_CODE >= VERSION_CODE(2026, 3, 0)
    delete this->socket_;
    this->socket_ = nullptr;    
#endif 

    for (const Client &client : this->clients_)
        client.socket->shutdown(SHUT_RDWR);
}

void StreamServerComponent::publish_sensor() {
#ifdef USE_BINARY_SENSOR
    if (this->connected_sensor_)
        this->connected_sensor_->publish_state(this->clients_.size() > 0);
#endif
#ifdef USE_SENSOR
    if (this->connection_count_sensor_)
        this->connection_count_sensor_->publish_state(this->clients_.size());
#endif
}

bool StreamServerComponent::is_client_allowed_(const struct sockaddr *client_addr) const {
    if (this->allowed_client_strings_.empty())
        return true;

    uint32_t peer_ipv4;
    if (!sockaddr_ipv4(client_addr, &peer_ipv4))
        return false;
    for (uint32_t allowed : this->allowed_clients_) {
        if (peer_ipv4 == allowed)
            return true;
    }
    return false;
}

void StreamServerComponent::accept() {
    struct sockaddr_storage client_addr;
    socklen_t client_addrlen = sizeof(client_addr);
    std::unique_ptr<socket::Socket> socket = this->socket_->accept(reinterpret_cast<struct sockaddr *>(&client_addr), &client_addrlen);
    if (!socket)
        return;

    socket->setblocking(false);

#if ESPHOME_VERSION_CODE >= VERSION_CODE(2026, 1, 0)
    std::string identifier = std::string{esphome::socket::SOCKADDR_STR_LEN, 0};
    auto identifier_span = std::span<char, esphome::socket::SOCKADDR_STR_LEN>(identifier.data(), identifier.size());
    identifier.resize(socket->getpeername_to(identifier_span));
#else
    std::string identifier = socket->getpeername();
#endif

    if (!this->is_client_allowed_(reinterpret_cast<const struct sockaddr *>(&client_addr))) {
        ESP_LOGW(TAG, "Rejected client %s: not in allowed_clients", identifier.c_str());
        socket->close();
        return;
    }

    this->clients_.emplace_back(std::move(socket), identifier, this->buf_head_);
    ESP_LOGD(TAG, "New client connected from %s", identifier.c_str());
    this->publish_sensor();
}

void StreamServerComponent::cleanup() {
    auto discriminator = [](const Client &client) { return !client.disconnected; };
    auto last_client = std::partition(this->clients_.begin(), this->clients_.end(), discriminator);
    if (last_client != this->clients_.end()) {
        this->clients_.erase(last_client, this->clients_.end());
        this->publish_sensor();
    }
}

void StreamServerComponent::read() {
    size_t len = 0;
    int available;
    while ((available = this->stream_->available()) > 0) {
        size_t free = this->buf_size_ - (this->buf_head_ - this->buf_tail_);
        if (free == 0) {
            // Only overwrite if nothing has been added yet, otherwise give flush() a chance to empty the buffer first.
            if (len > 0)
                return;

            ESP_LOGE(TAG, "Incoming bytes available, but outgoing buffer is full: stream will be corrupted!");
            free = std::min<size_t>(available, this->buf_size_);
            this->buf_tail_ += free;
            for (Client &client : this->clients_) {
                if (client.position < this->buf_tail_) {
                    ESP_LOGW(TAG, "Dropped %u pending bytes for client %s", this->buf_tail_ - client.position, client.identifier.c_str());
                    client.position = this->buf_tail_;
                }
            }
        }

        // Fill all available contiguous space in the ring buffer.
        len = std::min<size_t>(available, std::min<size_t>(this->buf_ahead(this->buf_head_), free));
        this->stream_->read_array(&this->buf_[this->buf_index(this->buf_head_)], len);
        this->buf_head_ += len;
    }
}

void StreamServerComponent::flush() {
    ssize_t written;
    this->buf_tail_ = this->buf_head_;
    for (Client &client : this->clients_) {
        if (client.disconnected || client.position == this->buf_head_)
            continue;

        // Split the write into two parts: from the current position to the end of the ring buffer, and from the start
        // of the ring buffer until the head. The second part might be zero if no wraparound is necessary.
        struct iovec iov[2];
        iov[0].iov_base = &this->buf_[this->buf_index(client.position)];
        iov[0].iov_len = std::min(this->buf_head_ - client.position, this->buf_ahead(client.position));
        iov[1].iov_base = &this->buf_[0];
        iov[1].iov_len = this->buf_head_ - (client.position + iov[0].iov_len);
        if ((written = client.socket->writev(iov, 2)) > 0) {
            client.position += written;
        } else if (written == 0 || errno == ECONNRESET) {
            ESP_LOGD(TAG, "Client %s disconnected", client.identifier.c_str());
            client.disconnected = true;
            continue;  // don't consider this client when calculating the tail position
        } else if (errno == EWOULDBLOCK || errno == EAGAIN) {
            // Expected if the (TCP) transmit buffer is full, nothing to do.
        } else {
            ESP_LOGE(TAG, "Failed to write to client %s with error %d!", client.identifier.c_str(), errno);
        }

        this->buf_tail_ = std::min(this->buf_tail_, client.position);
    }
}

void StreamServerComponent::write() {
    uint8_t buf[128];
    ssize_t read;
    for (Client &client : this->clients_) {
        if (client.disconnected)
            continue;

        while ((read = client.socket->read(&buf, sizeof(buf))) > 0)
            this->stream_->write_array(buf, read);

        if (read == 0 || errno == ECONNRESET) {
            ESP_LOGD(TAG, "Client %s disconnected", client.identifier.c_str());
            client.disconnected = true;
        } else if (errno == EWOULDBLOCK || errno == EAGAIN) {
            // Expected if the (TCP) receive buffer is empty, nothing to do.
        } else {
            ESP_LOGW(TAG, "Failed to read from client %s with error %d!", client.identifier.c_str(), errno);
        }
    }
}

StreamServerComponent::Client::Client(std::unique_ptr<esphome::socket::Socket> socket, std::string identifier, size_t position)
    : socket(std::move(socket)), identifier{identifier}, position{position} {}
