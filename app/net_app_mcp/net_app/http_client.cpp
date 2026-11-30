#include "net_app/http_client.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_fd = SOCKET;
using socket_pollfd = WSAPOLLFD;
static const socket_fd invalid_socket = INVALID_SOCKET;
static void close_socket(socket_fd fd) { closesocket(fd); }
static int last_socket_error() { return WSAGetLastError(); }
static bool connect_in_progress() { return last_socket_error() == WSAEWOULDBLOCK; }
static bool interrupted() { return last_socket_error() == WSAEINTR; }
static bool would_block() { return last_socket_error() == WSAEWOULDBLOCK; }
static void set_nonblocking(socket_fd fd) { u_long enabled = 1; ioctlsocket(fd, FIONBIO, &enabled); }
static int socket_poll(socket_pollfd *items, unsigned long count, int timeout) { return WSAPoll(items, count, timeout); }
static void init_sockets()
{
	static struct WinsockInit {
		WinsockInit() { WSADATA data; WSAStartup(MAKEWORD(2, 2), &data); }
	} instance;
	(void)instance;
}
#else
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_fd = int;
using socket_pollfd = pollfd;
static const socket_fd invalid_socket = -1;
static void close_socket(socket_fd fd) { close(fd); }
static int last_socket_error() { return errno; }
static bool connect_in_progress() { return last_socket_error() == EINPROGRESS; }
static bool interrupted() { return last_socket_error() == EINTR; }
static bool would_block() { return last_socket_error() == EAGAIN || last_socket_error() == EWOULDBLOCK; }
static void set_nonblocking(socket_fd fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }
static int socket_poll(socket_pollfd *items, unsigned long count, int timeout) { return poll(items, count, timeout); }
static void init_sockets() {}
#endif

static const size_t MAX_RESPONSE_SIZE = 4 * 1024 * 1024;

bool is_loopback_host_name(const std::string &host)
{
	std::string value = host;

	if (value.size() >= 2 && value.front() == '[' && value.back() == ']')
		value = value.substr(1, value.size() - 2);
	std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
		return static_cast<char>(std::tolower(c));
	});
	return value == "localhost" || value == "::1" ||
	       (value.size() > 4 && value.compare(0, 4, "127.") == 0 &&
	        value.find_first_not_of("0123456789.") == std::string::npos);
}

bool parse_http_endpoint(const std::string &base_url, HttpEndpoint *endpoint)
{
	std::string rest;
	std::string authority;
	size_t colon;

	if (!endpoint || base_url.compare(0, 7, "http://") != 0)
		return false;
	rest = base_url.substr(7);
	if (rest.empty() || rest.back() == ':' || rest.find('/') != std::string::npos ||
	    rest.find('@') != std::string::npos || rest.find('?') != std::string::npos ||
	    rest.find('#') != std::string::npos)
		return false;
	authority = rest;
	if (authority.front() == '[') {
		size_t close = authority.find(']');
		if (close == std::string::npos)
			return false;
		endpoint->host = authority.substr(1, close - 1);
		rest = authority.substr(close + 1);
		if (!rest.empty()) {
			if (rest.front() != ':')
				return false;
			rest.erase(rest.begin());
		}
	} else {
		colon = authority.rfind(':');
		if (colon != std::string::npos) {
			endpoint->host = authority.substr(0, colon);
			rest = authority.substr(colon + 1);
		} else {
			endpoint->host = authority;
			rest.clear();
		}
	}
	endpoint->port = 80;
	if (!rest.empty()) {
		char *end = nullptr;
		long port = std::strtol(rest.c_str(), &end, 10);
		if (!end || *end != '\0' || port < 1 || port > 65535)
			return false;
		endpoint->port = static_cast<int>(port);
	}
	return !endpoint->host.empty();
}

SocketHttpClient::SocketHttpClient(HttpEndpoint endpoint, int connect_timeout_ms,
				   int total_timeout_ms)
	: endpoint_(std::move(endpoint)), connect_timeout_ms_(connect_timeout_ms),
	  total_timeout_ms_(total_timeout_ms)
{
	init_sockets();
}

static int64_t elapsed_ms(const std::chrono::steady_clock::time_point &start)
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now() - start).count();
}

static bool wait_fd(socket_fd fd, short events, int timeout_ms)
{
	socket_pollfd item;
	int rc;

	item.fd = fd;
	item.events = events;
	item.revents = 0;
	do {
		rc = socket_poll(&item, 1, timeout_ms);
	} while (rc < 0 && interrupted());
	return rc > 0 && (item.revents & (events | POLLHUP | POLLERR)) != 0;
}

static bool parse_response(const std::string &wire, HttpResponse *response)
{
	size_t header_end = wire.find("\r\n\r\n");
	size_t line_end;
	std::string headers;
	std::string length_key = "\r\ncontent-length:";
	size_t length_pos;

	if (header_end == std::string::npos)
		return false;
	line_end = wire.find("\r\n");
	if (line_end == std::string::npos ||
	    sscanf(wire.c_str(), "HTTP/%*s %d", &response->status) != 1)
		return false;
	headers = wire.substr(0, header_end);
	std::transform(headers.begin(), headers.end(), headers.begin(), [](unsigned char c) {
		return static_cast<char>(std::tolower(c));
	});
	response->body = wire.substr(header_end + 4);
	length_pos = headers.find(length_key);
	if (length_pos != std::string::npos) {
		const char *start = headers.c_str() + length_pos + length_key.size();
		char *end = nullptr;
		unsigned long length = std::strtoul(start, &end, 10);
		if (end == start || response->body.size() < length)
			return false;
		response->body.resize(length);
	}
	return true;
}

HttpResponse SocketHttpClient::request(const std::string &method, const std::string &path,
					     const std::string &body)
{
	HttpResponse response;
	auto started = std::chrono::steady_clock::now();
	addrinfo hints;
	addrinfo *addresses = nullptr;
	socket_fd fd = invalid_socket;

	std::memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	if (getaddrinfo(endpoint_.host.c_str(), std::to_string(endpoint_.port).c_str(),
			&hints, &addresses) != 0) {
		response.error = "name resolution failed";
		return response;
	}
	for (addrinfo *address = addresses; address; address = address->ai_next) {
		fd = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
		if (fd == invalid_socket)
			continue;
		set_nonblocking(fd);
		int rc = connect(fd, address->ai_addr, static_cast<int>(address->ai_addrlen));
		if (rc != 0 && connect_in_progress()) {
			if (!wait_fd(fd, POLLOUT, connect_timeout_ms_)) {
				close_socket(fd);
				fd = invalid_socket;
				continue;
			}
			int error = 0;
			socklen_t size = sizeof(error);
			getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&error), &size);
			rc = error == 0 ? 0 : -1;
		}
		if (rc == 0)
			break;
		close_socket(fd);
		fd = invalid_socket;
	}
	freeaddrinfo(addresses);
	if (fd == invalid_socket) {
		response.error = "connection failed";
		return response;
	}
	std::string request = method + " /" + path + " HTTP/1.1\r\nHost: " +
		endpoint_.host + "\r\nAccept: application/json\r\nConnection: close\r\n";
	if (method != "GET" || !body.empty())
		request += "Content-Type: application/json\r\nContent-Length: " +
			std::to_string(body.size()) + "\r\n";
	request += "\r\n" + body;
	size_t sent = 0;
	while (sent < request.size()) {
		int remaining = total_timeout_ms_ - static_cast<int>(elapsed_ms(started));
		if (remaining <= 0 || !wait_fd(fd, POLLOUT, remaining)) {
			response.error = "request timeout";
			close_socket(fd);
			return response;
		}
		int count = send(fd, request.data() + sent,
			static_cast<int>(request.size() - sent), 0);
		if (count > 0)
			sent += static_cast<size_t>(count);
		else if (count < 0 && !interrupted() && !would_block()) {
			response.error = "send failed";
			close_socket(fd);
			return response;
		}
	}
	std::string wire;
	char buffer[8192];
	while (wire.size() <= MAX_RESPONSE_SIZE) {
		int remaining = total_timeout_ms_ - static_cast<int>(elapsed_ms(started));
		if (remaining <= 0 || !wait_fd(fd, POLLIN, remaining)) {
			response.error = "response timeout";
			close_socket(fd);
			return response;
		}
		int count = recv(fd, buffer, sizeof(buffer), 0);
		if (count > 0)
			wire.append(buffer, static_cast<size_t>(count));
		else if (count == 0)
			break;
		else if (!interrupted() && !would_block()) {
			response.error = "receive failed";
			close_socket(fd);
			return response;
		}
	}
	close_socket(fd);
	if (wire.size() > MAX_RESPONSE_SIZE || !parse_response(wire, &response)) {
		response.error = "invalid or oversized HTTP response";
		return response;
	}
	response.transport_ok = true;
	return response;
}
