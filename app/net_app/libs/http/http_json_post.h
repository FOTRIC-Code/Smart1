#ifndef NET_APP_LIBS_HTTP_JSON_POST_H
#define NET_APP_LIBS_HTTP_JSON_POST_H

/* POST a JSON body. Returns 0 when the response status is 2xx. */
int http_json_post(const char *url, const char *body);

#endif
