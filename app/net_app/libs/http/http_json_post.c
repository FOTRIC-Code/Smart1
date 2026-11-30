#include "http_json_post.h"

#include <curl/curl.h>
#include <string.h>

int http_json_post(const char *url, const char *body)
{
	CURL *curl;
	CURLcode code;
	struct curl_slist *headers = NULL;
	long status = 0;

	if (!url || !url[0] || !body)
		return -1;
	curl = curl_easy_init();
	if (!curl)
		return -1;
	headers = curl_slist_append(headers, "Content-Type: application/json");
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
	code = curl_easy_perform(curl);
	if (code == CURLE_OK)
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);
	return code == CURLE_OK && status >= 200 && status < 300 ? 0 : -1;
}
