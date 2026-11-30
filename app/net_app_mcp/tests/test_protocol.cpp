#include "config/config.h"
#include "mcp/json.h"
#include "mcp/security.h"
#include "mcp/service.h"
#include "net_app/health.h"
#include "net_app/http_client.h"
#include "rtp/alarm_buffer.h"
#include "rtp/alarm_client.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <deque>
#include <map>
#include <string>
#include <vector>

static void scenario(int number, bool condition)
{
	if (!condition)
		fprintf(stderr, "scenario %d failed\n", number);
	assert(condition);
}

class FakeHttpClient final : public HttpClient {
public:
	HttpResponse request(const std::string &method, const std::string &path,
		const std::string &body) override
	{
		methods.push_back(method);
		paths.push_back(path);
		bodies.push_back(body);
		if (responses.empty())
			return HttpResponse();
		HttpResponse result = responses.front();
		if (!repeat)
			responses.pop_front();
		return result;
	}

	HttpResponse upload_file(const std::string &path, const std::string &file_path) override
	{
		methods.push_back("POST");
		paths.push_back(path);
		bodies.push_back("file:" + file_path);
		if (responses.empty())
			return HttpResponse();
		HttpResponse result = responses.front();
		if (!repeat)
			responses.pop_front();
		return result;
	}

	bool repeat = false;
	std::deque<HttpResponse> responses;
	std::vector<std::string> methods;
	std::vector<std::string> paths;
	std::vector<std::string> bodies;
};

static HttpResponse backend(const char *body, int status = 200)
{
	HttpResponse response;
	response.transport_ok = true;
	response.status = status;
	response.body = body;
	return response;
}

struct Fixture {
	Fixture() : client(std::make_shared<FakeHttpClient>()), health(client),
		alarm_buffer(256), alarm("127.0.0.1", 8001, alarm_buffer),
		tools(client, health, alarm), service("127.0.0.1", 12000, "", {}, tools)
	{
	}

	Fixture(const std::string &token) : client(std::make_shared<FakeHttpClient>()), health(client),
		alarm_buffer(256), alarm("127.0.0.1", 8001, alarm_buffer),
		tools(client, health, alarm), service("127.0.0.1", 12000, token, {}, tools)
	{
	}

	bool make_ready()
	{
		client->repeat = true;
		client->responses.push_back(backend("{\"code\":0,\"message\":\"OK\",\"data\":{\"id\":\"cube\"}}"));
		health.start();
		for (int i = 0; i < 100 && health.snapshot().state != HealthState::Ready; ++i)
			usleep(10000);
		health.stop();
		client->repeat = false;
		client->responses.clear();
		client->methods.clear();
		client->paths.clear();
		client->bodies.clear();
		return health.snapshot().state == HealthState::Ready;
	}

	std::shared_ptr<FakeHttpClient> client;
	HealthMonitor health;
	AlarmEventBuffer alarm_buffer;
	RtpAlarmClient alarm;
	ToolRegistry tools;
	McpService service;
};

static McpHttpRequest modern(const std::string &method, const std::string &params,
			     const std::string &name = "")
{
	McpHttpRequest request;
	request.method = "POST";
	request.uri = "/mcp";
	request.headers = {{"Host", "127.0.0.1:12000"},
		{"MCP-Protocol-Version", "2026-07-28"}, {"Mcp-Method", method}};
	if (!name.empty())
		request.headers.emplace_back("Mcp-Name", name);
	request.body = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"" + method +
		"\",\"params\":" + params + "}";
	return request;
}

static std::string meta(const std::string &extra = "")
{
	return "{\"_meta\":{\"io.modelcontextprotocol/protocolVersion\":\"2026-07-28\","
		"\"io.modelcontextprotocol/clientCapabilities\":{}}" + extra + "}";
}

static McpHttpRequest legacy(const std::string &method, const std::string &params,
			     bool with_id = true)
{
	McpHttpRequest request;
	request.method = "POST";
	request.uri = "/mcp";
	request.headers = {{"Host", "localhost:12000"},
		{"MCP-Protocol-Version", "2025-11-25"}};
	request.body = "{\"jsonrpc\":\"2.0\"," + std::string(with_id ? "\"id\":\"a\"," : "") +
		"\"method\":\"" + method + "\",\"params\":" + params + "}";
	return request;
}

static int error_code(const McpHttpResponse &response)
{
	Json root = json_parse(response.body);
	const cJSON *error = json_member(root.get(), "error");
	const cJSON *code = json_member(error, "code");
	return cJSON_IsNumber(code) ? code->valueint : 0;
}

static std::string response_header(const McpHttpResponse &response, const std::string &name)
{
	for (const auto &item : response.headers) {
		if (item.first == name)
			return item.second;
	}
	return std::string();
}

static bool supported_version_pair(const cJSON *versions)
{
	return cJSON_IsArray(versions) && cJSON_GetArraySize(versions) == 2 &&
		strcmp(cJSON_GetArrayItem(versions, 0)->valuestring, "2026-07-28") == 0 &&
		strcmp(cJSON_GetArrayItem(versions, 1)->valuestring, "2025-11-25") == 0;
}

static const cJSON *tool_named(const cJSON *tools, const char *name)
{
	for (const cJSON *tool = tools->child; tool; tool = tool->next) {
		const cJSON *item_name = json_member(tool, "name");
		if (cJSON_IsString(item_name) && strcmp(item_name->valuestring, name) == 0)
			return tool;
	}
	return nullptr;
}

static bool required_member(const cJSON *schema, const char *name)
{
	const cJSON *required = json_member(schema, "required");
	for (const cJSON *item = required ? required->child : nullptr; item; item = item->next) {
		if (cJSON_IsString(item) && strcmp(item->valuestring, name) == 0)
			return true;
	}
	return false;
}

int main()
{
	{
		ConfigResult config = load_config({});
		scenario(1, config.ok && config.config.host == "0.0.0.0");
		config = load_config({{"NET_APP_MCP_HOST", "0.0.0.0"}});
		scenario(2, config.ok && config.config.port == 12000 &&
			config.config.token.empty());
		config = load_config({{"NET_APP_MCP_BASE_URL", "http://192.0.2.1"}});
		scenario(3, !config.ok);
		scenario(4, !constant_time_equal(std::string(256, '\0'), std::string()));
	}
	{
		Fixture fixture;
		McpHttpResponse reply = fixture.service.handle(modern("server/discover", meta()));
		Json root = json_parse(reply.body);
		const cJSON *result = json_member(root.get(), "result");
		const cJSON *result_meta = json_member(result, "_meta");
		scenario(10, reply.status == 200 &&
			supported_version_pair(json_member(result, "supportedVersions")) &&
			cJSON_IsObject(json_member(result, "capabilities")) &&
			cJSON_IsObject(json_member(result_meta, "io.modelcontextprotocol/serverInfo")) &&
			!json_member(result, "protocolVersion") && !json_member(result, "serverInfo") &&
			strcmp(json_member(result, "resultType")->valuestring, "complete") == 0 &&
			cJSON_IsNumber(json_member(result, "ttlMs")) &&
			strcmp(json_member(result, "cacheScope")->valuestring, "private") == 0);
		McpHttpRequest mismatch = modern("server/discover", meta());
		mismatch.headers[2].second = "tools/list";
		reply = fixture.service.handle(mismatch);
		scenario(11, reply.status == 400 && error_code(reply) == -32020);
		McpHttpRequest unsupported = modern("server/discover", meta());
		unsupported.headers[1].second = "2024-01-01";
		reply = fixture.service.handle(unsupported);
		root = json_parse(reply.body);
		scenario(12, reply.status == 400 && error_code(reply) == -32022 &&
			supported_version_pair(json_member(json_member(json_member(root.get(), "error"), "data"), "supported")));
		scenario(13, error_code(fixture.service.handle(modern("server/discover", "{}"))) == -32602);
		scenario(14, error_code(fixture.service.handle(modern("server/discover",
			"{\"_meta\":{\"io.modelcontextprotocol/protocolVersion\":\"2026-07-28\",\"clientCapabilities\":{}}}"))) == -32602);

		reply = fixture.service.handle(legacy("initialize",
			"{\"protocolVersion\":\"2024-11-05\",\"capabilities\":{}}"));
		root = json_parse(reply.body);
		result = json_member(root.get(), "result");
		scenario(15, reply.status == 200 &&
			strcmp(json_member(result, "protocolVersion")->valuestring, "2025-11-25") == 0 &&
			!json_member(result, "resultType") && !json_member(result, "ttlMs"));
		reply = fixture.service.handle(legacy("initialize", "{\"protocolVersion\":\"2025-11-25\"}"));
		scenario(16, error_code(reply) == -32602);
		reply = fixture.service.handle(legacy("ping", "{}"));
		scenario(17, reply.status == 200 && cJSON_IsObject(json_member(json_parse(reply.body).get(), "result")));
		reply = fixture.service.handle(legacy("notifications/initialized", "{}", false));
		scenario(18, reply.status == 202 && reply.body.empty());

		reply = fixture.service.handle(modern("tools/list", meta()));
		root = json_parse(reply.body);
		result = json_member(root.get(), "result");
		const cJSON *list = json_member(result, "tools");
		scenario(19, cJSON_GetArraySize(list) == 66 &&
			cJSON_IsObject(json_member(json_member(result, "_meta"), "io.modelcontextprotocol/serverInfo")));
		bool schemas_valid = true;
		for (const cJSON *tool = list->child; tool; tool = tool->next) {
			const cJSON *schema = json_member(tool, "inputSchema");
			const cJSON *annotations = json_member(tool, "annotations");
			bool read_only = cJSON_IsTrue(json_member(annotations, "readOnlyHint"));
			schemas_valid = schemas_valid && cJSON_IsFalse(json_member(schema, "additionalProperties")) &&
				cJSON_IsBool(json_member(annotations, "destructiveHint"));
			if (read_only) {
				schemas_valid = schemas_valid && cJSON_IsFalse(json_member(annotations, "destructiveHint"));
			} else {
				const cJSON *name = json_member(tool, "name");
				bool upgrade = cJSON_IsString(name) &&
					strcmp(name->valuestring, "net_app_upgrade_device") == 0;
				schemas_valid = schemas_valid && cJSON_IsTrue(json_member(annotations, "destructiveHint")) &&
					required_member(schema, upgrade ? "file_path" : "value");
			}
		}
		scenario(20, schemas_valid);
		const cJSON *restart_tool = tool_named(list, "net_app_restart");
		const cJSON *restart_annotations = json_member(restart_tool, "annotations");
		scenario(59, cJSON_IsFalse(json_member(restart_annotations, "readOnlyHint")) &&
			cJSON_IsTrue(json_member(restart_annotations, "destructiveHint")) &&
			cJSON_IsFalse(json_member(restart_annotations, "idempotentHint")));
		reply = fixture.service.handle(legacy("tools/list", "{}"));
		scenario(60, cJSON_GetArraySize(json_member(json_member(json_parse(reply.body).get(), "result"), "tools")) == 66);

		reply = fixture.service.handle(legacy("tools/call",
			"{\"name\":\"net_app_status\",\"arguments\":{},\"_meta\":{\"trace\":\"legacy\"}}"));
		root = json_parse(reply.body);
		result = json_member(root.get(), "result");
		const cJSON *structured = json_member(result, "structuredContent");
		scenario(21, strcmp(json_member(structured, "state")->valuestring, "DOWN") == 0 &&
			json_member(structured, "last_success") && json_member(structured, "last_error") &&
			json_member(structured, "device_info") && !json_member(result, "resultType"));

		reply = fixture.service.handle(legacy("tools/call",
			"{\"name\":\"net_app_get_streaming_channel_status\",\"arguments\":{\"stream_id\":\"1\"}}"));
		scenario(22, cJSON_IsTrue(json_member(json_member(json_parse(reply.body).get(), "result"), "isError")) &&
			fixture.client->paths.empty());
		reply = fixture.service.handle(legacy("tools/call",
			"{\"name\":\"net_app_status\",\"arguments\":{\"extra\":1}}"));
		scenario(23, cJSON_IsTrue(json_member(json_member(json_parse(reply.body).get(), "result"), "isError")));
		reply = fixture.service.handle(legacy("tools/call",
			"{\"name\":\"net_app_device_info\",\"arguments\":{}}"));
		root = json_parse(reply.body);
		structured = json_member(json_member(root.get(), "result"), "structuredContent");
		scenario(24, strcmp(json_member(json_member(structured, "error"), "kind")->valuestring,
			"NET_APP_UNAVAILABLE") == 0 && fixture.client->paths.empty());
		scenario(25, fixture.make_ready());

		fixture.client->responses.push_back(backend("{\"code\":-4,\"message\":\"bad stream\",\"data\":null}"));
		reply = fixture.service.handle(legacy("tools/call",
			"{\"name\":\"net_app_get_streaming_channel_status\",\"arguments\":{\"stream_id\":999}}"));
		root = json_parse(reply.body);
		result = json_member(root.get(), "result");
		structured = json_member(result, "structuredContent");
		scenario(26, cJSON_IsTrue(json_member(result, "isError")) &&
			json_member(structured, "error") && fixture.client->paths.back() ==
			"streaming/channels/999/status");
		scenario(27, json_member(json_member(structured, "error"), "code")->valueint == -4);

		fixture.client->responses.push_back(backend("{\"code\":0,\"message\":\"OK\",\"data\":{\"id\":7}}"));
		reply = fixture.service.handle(modern("tools/call",
			meta(",\"name\":\"net_app_get_image_flip\",\"arguments\":{\"channel_id\":7}"),
			"net_app_get_image_flip"));
		root = json_parse(reply.body);
		result = json_member(root.get(), "result");
		scenario(28, !cJSON_IsTrue(json_member(result, "isError")) &&
			json_member(result, "content") && json_member(result, "structuredContent") &&
			json_member(result, "resultType") &&
			cJSON_IsObject(json_member(json_member(result, "_meta"), "io.modelcontextprotocol/serverInfo")) &&
			fixture.client->paths.back() == "image/channels/7/image_flip");
		McpHttpRequest wrong_name = modern("tools/call",
			meta(",\"name\":\"net_app_get_image_flip\",\"arguments\":{\"channel_id\":7}"),
			"net_app_get_image_params");
		reply = fixture.service.handle(wrong_name);
		scenario(29, reply.status == 400 && error_code(reply) == -32020);


		fixture.client->responses.push_back(backend("{\"code\":0,\"message\":\"OK\",\"data\":{\"time_mode\":1}}"));
		reply = fixture.service.handle(legacy("tools/call", "{\"name\":\"net_app_get_time\",\"arguments\":{}}"));
		scenario(70, fixture.client->methods.back() == "GET" && fixture.client->paths.back() == "system/time" &&
			fixture.client->bodies.back().empty());
		fixture.client->responses.push_back(backend("{\"code\":0,\"message\":\"OK\",\"data\":{}}"));
		reply = fixture.service.handle(legacy("tools/call",
			"{\"name\":\"net_app_set_thermal_params\",\"arguments\":{\"value\":{\"emissivity\":0.95}}}"));
		scenario(71, fixture.client->methods.back() == "PUT" && fixture.client->paths.back() == "thermal/thermal_params" &&
			fixture.client->bodies.back() == "{\"emissivity\":0.95}");
		fixture.client->responses.push_back(backend("{\"code\":0,\"message\":\"OK\",\"data\":{}}"));
		reply = fixture.service.handle(legacy("tools/call",
			"{\"name\":\"net_app_test_ftp\",\"arguments\":{\"value\":{\"ip\":\"127.0.0.1\"}}}"));
		scenario(72, fixture.client->methods.back() == "POST" && fixture.client->paths.back() == "system/ftp/test" &&
			fixture.client->bodies.back() == "{\"ip\":\"127.0.0.1\"}");
		fixture.client->responses.push_back(backend("{\"code\":0,\"message\":\"OK\",\"data\":{\"total\":0}}"));
		reply = fixture.service.handle(legacy("tools/call",
			"{\"name\":\"net_app_search_alarm_data\",\"arguments\":{\"alarm_type\":3,\"channel_id\":101,\"start_timestamp_us\":1000000,\"stop_timestamp_us\":2000000,\"page_no\":2,\"page_size\":0}}"));
		scenario(73, fixture.client->methods.back() == "GET" && fixture.client->paths.back() ==
			"storage/alarm_datas?alarm_type=3&channel_id=101&start_timestamp_us=1000000&stop_timestamp_us=2000000&page_no=2&page_size=0");
		fixture.client->responses.push_back(backend("{\"code\":0,\"message\":\"OK\",\"data\":null}"));
		reply = fixture.service.handle(legacy("tools/call", "{\"name\":\"net_app_restart\",\"arguments\":{\"value\":{}}}"));
		scenario(74, fixture.client->methods.back() == "PUT" && fixture.client->paths.back() == "system/device_restart" &&
			fixture.client->bodies.back() == "{}");
		fixture.client->responses.push_back(backend("{\"code\":0,\"message\":\"OK\",\"data\":null}"));
		reply = fixture.service.handle(legacy("tools/call",
			"{\"name\":\"net_app_upgrade_device\",\"arguments\":{\"file_path\":\"/tmp/fw.bin\"}}"));
		scenario(77, fixture.client->methods.back() == "POST" &&
			fixture.client->paths.back() == "system/device_upgrade" &&
			fixture.client->bodies.back() == "file:/tmp/fw.bin");
		size_t before_invalid = fixture.client->paths.size();
		reply = fixture.service.handle(legacy("tools/call", "{\"name\":\"net_app_set_time\",\"arguments\":{}}"));
		scenario(75, cJSON_IsTrue(json_member(json_member(json_parse(reply.body).get(), "result"), "isError")) &&
			fixture.client->paths.size() == before_invalid);
		reply = fixture.service.handle(legacy("tools/call", "{\"name\":\"net_app_get_alarm_trigger\",\"arguments\":{\"type\":1}}"));
		scenario(76, cJSON_IsTrue(json_member(json_member(json_parse(reply.body).get(), "result"), "isError")) &&
			fixture.client->paths.size() == before_invalid);

		reply = fixture.service.handle(modern("resources/read", meta(",\"uri\":\"net_app://missing\""),
			"net_app://missing"));
		scenario(30, error_code(reply) == -32602);
		reply = fixture.service.handle(legacy("resources/read",
			"{\"uri\":\"net_app://missing\",\"_meta\":{\"trace\":\"legacy\"}}"));
		scenario(31, error_code(reply) == -32002);
		reply = fixture.service.handle(legacy("resources/read",
			"{\"uri\":\"net_app://status\",\"_meta\":{}}"));
		scenario(32, reply.status == 200);
		reply = fixture.service.handle(modern("resources/read", meta(",\"uri\":\"net_app://status\""),
			"net_app://status"));
		root = json_parse(reply.body);
		scenario(33, reply.status == 200 && json_member(json_member(root.get(), "result"), "ttlMs"));
		reply = fixture.service.handle(modern("resources/list", meta()));
		scenario(34, json_member(json_member(json_parse(reply.body).get(), "result"), "cacheScope"));
		reply = fixture.service.handle(modern("prompts/list", meta()));
		scenario(35, reply.status == 404 && error_code(reply) == -32601);

		McpHttpRequest get = legacy("ping", "{}");
		get.method = "GET";
		scenario(36, fixture.service.handle(get).status == 405);
		get.method = "DELETE";
		scenario(37, fixture.service.handle(get).status == 405);
		get = legacy("ping", "{}");
		get.uri = "/other";
		scenario(38, fixture.service.handle(get).status == 404);
		McpHttpRequest missing_id = legacy("ping", "{}", false);
		McpHttpResponse missing_id_reply = fixture.service.handle(missing_id);
		scenario(39, missing_id_reply.status == 400 && error_code(missing_id_reply) == -32600);
	}
	{
		Fixture fixture;
		McpService lan("0.0.0.0", 12000, "", {}, fixture.tools);
		McpHttpRequest request = legacy("ping", "{}");
		request.headers[0].second = "192.168.123.100:12000";
		scenario(48, lan.handle(request).status == 200);
		request.headers[0].second = "10.1.2.3:12000";
		scenario(49, lan.handle(request).status == 200);
		request.headers[0].second = "8.8.8.8:12000";
		scenario(150, lan.handle(request).status == 403);
		request.headers[0].second = "smartone.example:12000";
		scenario(151, lan.handle(request).status == 403);
	}
	{
		Fixture fixture("secret");
		McpHttpRequest request = legacy("ping", "{}");
		McpHttpResponse reply = fixture.service.handle(request);
		scenario(40, reply.status == 401 &&
			response_header(reply, "WWW-Authenticate") == "Bearer realm=\"net_app_mcp\"");
		request.headers.emplace_back("Authorization", "Bearer wrong");
		scenario(41, fixture.service.handle(request).status == 401);
		request.headers.back().second = "Bearer secret";
		scenario(42, fixture.service.handle(request).status == 200);
		request.headers[0].second = "example.com";
		scenario(43, fixture.service.handle(request).status == 403);
		request.headers[0].second = "127.0.0.1:12000";
		request.headers.emplace_back("Origin", "https://example.com");
		scenario(44, fixture.service.handle(request).status == 403);
		request.headers.back().second = "http://localhost:12000";
		scenario(45, fixture.service.handle(request).status == 200);
		request.headers[0].second = "127.0.0.1:12001";
		scenario(46, fixture.service.handle(request).status == 403);
		request.headers[0].second = "127.0.0.1:12000";
		request.headers.back().second = "http://localhost:12001";
		scenario(47, fixture.service.handle(request).status == 403);
	}
	{
		Fixture fixture;
		scenario(50, fixture.make_ready());
		Json status = fixture.health.status_json();
		scenario(51, strcmp(json_member(status.get(), "state")->valuestring, "READY") == 0 &&
			strcmp(json_member(json_member(status.get(), "device_info"), "id")->valuestring, "cube") == 0 &&
			strcmp(json_member(status.get(), "uvc_ready")->valuestring, "UNKNOWN") == 0);
		McpHttpRequest backend_call = modern("tools/call",
			meta(",\"name\":\"net_app_device_info\",\"arguments\":{}"),
			"net_app_device_info");
		scenario(52, fixture.service.should_async(backend_call));
		McpHttpRequest status_call = legacy("tools/call",
			"{\"name\":\"net_app_status\",\"arguments\":{}}");
		scenario(53, !fixture.service.should_async(status_call));
		McpHttpResponse overloaded = fixture.service.overloaded(backend_call);
		scenario(54, overloaded.status == 503 && error_code(overloaded) == -32603);
		McpHttpRequest alarm_call = legacy("tools/call",
			"{\"name\":\"net_app_alarm_events\",\"arguments\":{\"limit\":10}}");
		scenario(55, !fixture.service.should_async(alarm_call));
		AlarmEvent event;
		event.type = 3;
		event.alarm_id = 77;
		event.timestamp_us = 1710000000000000ULL;
		event.serial_no = "SN1";
		event.device_name = "Cube";
		event.device_ip = "192.168.1.10";
		event.link_port = 80;
		event.source_ip = "192.168.1.10";
		event.source_port = 80;
		event.channel_id = 101;
		event.temperature = 85.25f;
		event.threshold = 80.0f;
		event.message = "high temp";
		scenario(56, fixture.alarm_buffer.append(std::move(event)) == 1);
		McpHttpResponse alarm_reply = fixture.service.handle(alarm_call);
		Json alarm_root = json_parse(alarm_reply.body);
		const cJSON *alarm_result = json_member(alarm_root.get(), "result");
		const cJSON *alarm_structured = json_member(alarm_result, "structuredContent");
		const cJSON *alarm_events = json_member(alarm_structured, "events");
		const cJSON *first_alarm = cJSON_GetArrayItem(alarm_events, 0);
		scenario(57, cJSON_GetArraySize(alarm_events) == 1 &&
			json_member(alarm_structured, "next_cursor")->valueint == 1 &&
			json_member(first_alarm, "alarm_id")->valueint == 77 &&
			strcmp(json_member(first_alarm, "message")->valuestring, "high temp") == 0 &&
			json_member(alarm_structured, "stream"));
		McpHttpResponse status_reply = fixture.service.handle(status_call);
		Json status_root = json_parse(status_reply.body);
		const cJSON *status_result = json_member(status_root.get(), "result");
		scenario(58, json_member(
			json_member(status_result, "structuredContent"), "alarm_stream"));
	}
	printf("protocol scenarios passed\n");
	return 0;
}
