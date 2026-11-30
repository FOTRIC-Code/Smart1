#ifndef NET_APP_MCP_HTTP_CLIENT_H
#define NET_APP_MCP_HTTP_CLIENT_H

#include <memory>
#include <string>

struct HttpEndpoint {
	std::string host;
	int port = 80;
};

struct HttpResponse {
	bool transport_ok = false;
	int status = 0;
	std::string body;
	std::string error;
};

class HttpClient {
public:
	virtual ~HttpClient() = default;
	virtual HttpResponse request(const std::string &method, const std::string &path,
		const std::string &body) = 0;
	virtual HttpResponse upload_file(const std::string &path, const std::string &file_path)
	{
		HttpResponse response;
		response.error = "multipart upload is unavailable in this build";
		return response;
	}
	HttpResponse get(const std::string &path)
	{
		return request("GET", path, std::string());
	}
};

class SocketHttpClient final : public HttpClient {
public:
	SocketHttpClient(HttpEndpoint endpoint, int connect_timeout_ms, int total_timeout_ms);
	HttpResponse request(const std::string &method, const std::string &path,
		const std::string &body) override;

private:
	HttpEndpoint endpoint_;
	int connect_timeout_ms_;
	int total_timeout_ms_;
};

bool parse_http_endpoint(const std::string &base_url, HttpEndpoint *endpoint);
bool is_loopback_host_name(const std::string &host);

#ifdef NET_APP_MCP_WITH_CURL
class CurlHttpClient final : public HttpClient {
public:
	CurlHttpClient(std::string base_url, int connect_timeout_ms, int total_timeout_ms);
	HttpResponse request(const std::string &method, const std::string &path,
		const std::string &body) override;
	HttpResponse upload_file(const std::string &path, const std::string &file_path) override;

private:
	std::string base_url_;
	int connect_timeout_ms_;
	int total_timeout_ms_;
};
#endif

#endif
