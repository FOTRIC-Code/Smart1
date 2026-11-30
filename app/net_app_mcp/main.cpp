#include "config/config.h"
#include "log.h"
#include "mcp/service.h"
#include "mongoose.h"
#include "net_app/health.h"
#include "net_app/http_client.h"
#include "platform/async_executor.h"
#include "rtp/alarm_buffer.h"
#include "rtp/alarm_client.h"
#include "tools/registry.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#ifdef NET_APP_MCP_WITH_CURL
#include <curl/curl.h>
#endif

static const size_t kWorkerCount = 1;
static const size_t kWorkerQueueCapacity = 32;

static volatile std::sig_atomic_t g_running = 1;

struct PendingResponse {
	unsigned long connection_id;
	McpHttpResponse response;
};

static void on_signal(int)
{
	g_running = 0;
}

static std::string string_of(mg_str value)
{
	return std::string(value.buf, value.len);
}

static void send_response(mg_connection *connection, const McpHttpResponse &result)
{
	std::string headers = "Cache-Control: no-store\r\n";
	if (!result.content_type.empty())
		headers += "Content-Type: " + result.content_type + "\r\n";
	if (result.status == 405)
		headers += "Allow: POST\r\n";
	for (const auto &item : result.headers)
		headers += item.first + ": " + item.second + "\r\n";
	mg_http_reply(connection, result.status, headers.c_str(), "%.*s",
		static_cast<int>(result.body.size()), result.body.c_str());
}

class AsyncRuntime {
public:
	explicit AsyncRuntime(McpService &service)
		: service_(service), executor_(kWorkerCount, kWorkerQueueCapacity)
	{
	}

	bool enqueue(unsigned long connection_id, const McpHttpRequest &request)
	{
		std::shared_ptr<McpHttpRequest> pending =
			std::make_shared<McpHttpRequest>(request);
		return executor_.submit([this, connection_id, pending] {
			McpHttpResponse response = service_.handle(*pending);
			std::lock_guard<std::mutex> lock(responses_mutex_);
			responses_.push_back(PendingResponse{connection_id, std::move(response)});
		});
	}

	void drain(mg_mgr *manager)
	{
		std::deque<PendingResponse> ready;
		{
			std::lock_guard<std::mutex> lock(responses_mutex_);
			ready.swap(responses_);
		}
		for (PendingResponse &pending : ready) {
			for (mg_connection *connection = manager->conns; connection;
			     connection = connection->next) {
				if (connection->id == pending.connection_id) {
					send_response(connection, pending.response);
					break;
				}
			}
		}
	}

	void stop()
	{
		executor_.stop();
	}

	McpService &service()
	{
		return service_;
	}

private:
	McpService &service_;
	AsyncExecutor executor_;
	std::mutex responses_mutex_;
	std::deque<PendingResponse> responses_;
};

static void http_event(mg_connection *connection, int event, void *event_data)
{
	if (event != MG_EV_HTTP_MSG)
		return;
	mg_http_message *message = static_cast<mg_http_message *>(event_data);
	AsyncRuntime *runtime = static_cast<AsyncRuntime *>(connection->fn_data);
	McpHttpRequest request;

	request.method = string_of(message->method);
	request.uri = string_of(message->uri);
	request.body = string_of(message->body);
	for (size_t i = 0; i < MG_MAX_HTTP_HEADERS && message->headers[i].name.buf; ++i) {
		request.headers.emplace_back(string_of(message->headers[i].name),
			string_of(message->headers[i].value));
	}
	if (runtime->service().should_async(request)) {
		if (!runtime->enqueue(connection->id, request)) {
			LOGW("worker queue full, connection id=%lu", connection->id);
			send_response(connection, runtime->service().overloaded(request));
		}
		return;
	}
	send_response(connection, runtime->service().handle(request));
}

int main()
{
	std::signal(SIGINT, on_signal);
	std::signal(SIGTERM, on_signal);
	log_init();
	ConfigResult loaded = load_config_from_env();
	if (!loaded.ok) {
		LOGE("configuration rejected: %s", loaded.error.c_str());
		log_close();
		return 2;
	}
	Config &config = loaded.config;
	HttpEndpoint endpoint;
	parse_http_endpoint(config.base_url, &endpoint);
#ifdef NET_APP_MCP_WITH_CURL
	curl_global_init(CURL_GLOBAL_DEFAULT);
	std::shared_ptr<HttpClient> client = std::make_shared<CurlHttpClient>(
		config.base_url, config.connect_timeout_ms, config.total_timeout_ms);
#else
	std::shared_ptr<HttpClient> client = std::make_shared<SocketHttpClient>(
		endpoint, config.connect_timeout_ms, config.total_timeout_ms);
#endif
	HealthMonitor health(client);
	AlarmEventBuffer alarm_buffer(256);
	RtpAlarmClient alarm_client(endpoint.host, config.rtp_port, alarm_buffer);
	ToolRegistry tools(client, health, alarm_client);
	McpService service(config.host, config.port, config.token, config.allowed_hosts, tools);
	AsyncRuntime runtime(service);
	mg_mgr manager;
	mg_mgr_init(&manager);
	std::string listen_url = "http://" +
		(config.host.find(':') != std::string::npos ? "[" + config.host + "]" : config.host) +
		":" + std::to_string(config.port);
	mg_connection *listener = mg_http_listen(&manager, listen_url.c_str(), http_event, &runtime);
	if (!listener) {
		LOGE("listen failed: %s", listen_url.c_str());
		mg_mgr_free(&manager);
#ifdef NET_APP_MCP_WITH_CURL
		curl_global_cleanup();
#endif
		log_close();
		return 1;
	}
	health.start();
	alarm_client.start(&manager);
	LOGI("MCP listening on %s/mcp", listen_url.c_str());
	while (g_running) {
		mg_mgr_poll(&manager, 10);
		runtime.drain(&manager);
		alarm_client.tick();
	}
	alarm_client.stop();
	runtime.stop();
	runtime.drain(&manager);
	mg_mgr_poll(&manager, 0);
	health.stop();
	mg_mgr_free(&manager);
#ifdef NET_APP_MCP_WITH_CURL
	curl_global_cleanup();
#endif
	LOGI("stopped");
	log_close();
	return 0;
}
