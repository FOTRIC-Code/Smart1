#include "net_app/http_client.h"

#ifdef NET_APP_MCP_WITH_CURL
#include <curl/curl.h>

#include <cstdint>
#include <filesystem>

static size_t append_body(char *data, size_t size, size_t count, void *context)
{
	size_t bytes = size * count;
	std::string *body = static_cast<std::string *>(context);

	if (bytes > 4 * 1024 * 1024 || body->size() > 4 * 1024 * 1024 - bytes)
		return 0;
	body->append(data, bytes);
	return bytes;
}

CurlHttpClient::CurlHttpClient(std::string base_url, int connect_timeout_ms,
			       int total_timeout_ms)
	: base_url_(std::move(base_url)), connect_timeout_ms_(connect_timeout_ms),
	  total_timeout_ms_(total_timeout_ms)
{
}

HttpResponse CurlHttpClient::request(const std::string &method, const std::string &path,
				     const std::string &body)
{
	HttpResponse response;
	CURL *curl = curl_easy_init();
	curl_slist *headers = nullptr;
	std::string url = base_url_ + "/" + path;

	if (!curl) {
		response.error = "curl initialization failed";
		return response;
	}
	curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(connect_timeout_ms_));
	curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(total_timeout_ms_));
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, append_body);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response.body);
	if (method != "GET" || !body.empty()) {
		headers = curl_slist_append(headers, "Content-Type: application/json");
		curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
		curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
	}
	CURLcode code = curl_easy_perform(curl);
	if (code != CURLE_OK) {
		response.error = code == CURLE_OPERATION_TIMEDOUT ? "timeout: " : "";
		response.error += curl_easy_strerror(code);
	} else {
		long status = 0;
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
		response.status = static_cast<int>(status);
		response.transport_ok = true;
	}
	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);
	return response;
}

HttpResponse CurlHttpClient::upload_file(const std::string &path,
					 const std::string &file_path)
{
	static const uintmax_t kMaxUploadSize = 128ULL * 1024ULL * 1024ULL;
	HttpResponse response;
	std::error_code filesystem_error;
	std::filesystem::path local(file_path);
	curl_slist *headers = nullptr;
	CURL *curl = nullptr;
	curl_mime *mime = nullptr;
	curl_mimepart *part = nullptr;

	if (!std::filesystem::is_regular_file(local, filesystem_error)) {
		response.error = "upgrade file does not exist or is not a regular file";
		return response;
	}
	uintmax_t size = std::filesystem::file_size(local, filesystem_error);
	if (filesystem_error || size == 0 || size > kMaxUploadSize) {
		response.error = "upgrade file is empty, unreadable or exceeds 128 MiB";
		return response;
	}
	curl = curl_easy_init();
	if (!curl) {
		response.error = "curl initialization failed";
		return response;
	}
	mime = curl_mime_init(curl);
	part = mime ? curl_mime_addpart(mime) : nullptr;
	if (!mime || !part) {
		response.error = "multipart initialization failed";
		curl_easy_cleanup(curl);
		return response;
	}
	const std::string filename = local.filename().string();
	const std::string local_path = local.string();
	const std::string url = base_url_ + "/" + path;
	curl_mime_name(part, "file");
	curl_mime_filename(part, filename.c_str());
	curl_mime_filedata(part, local_path.c_str());
	headers = curl_slist_append(headers, "Accept: application/json");
	curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(connect_timeout_ms_));
	curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(total_timeout_ms_));
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, append_body);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response.body);
	CURLcode code = curl_easy_perform(curl);
	if (code != CURLE_OK) {
		response.error = code == CURLE_OPERATION_TIMEDOUT ? "timeout: " : "";
		response.error += curl_easy_strerror(code);
	} else {
		long status = 0;
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
		response.status = static_cast<int>(status);
		response.transport_ok = true;
	}
	curl_mime_free(mime);
	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);
	return response;
}
#endif
