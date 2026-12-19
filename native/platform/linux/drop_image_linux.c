// 网页下载和浏览器直接给出的原图共用大小限制、文件头识别和临时文件写入。
#include "drop_image_linux.h"
#include "attachment_cache.h"
#include "log.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE_MAX_BYTES (128 * 1024 * 1024)
// 打不开的地址要尽快退回 PNG，不能让置物架一直停在“正在下载”。
#define REMOTE_IMAGE_CONNECT_TIMEOUT_MS 8000L
#define REMOTE_IMAGE_TIMEOUT_MS 20000L
#define REMOTE_IMAGE_LOW_SPEED_BYTES 1024L
#define REMOTE_IMAGE_LOW_SPEED_TIME_SECONDS 8L

typedef struct ImageSink
{
    FILE *file;
    size_t written;
    unsigned char header[4096];
} ImageSink;

static size_t image_write(char *part, size_t size, size_t count, void *data)
{
    ImageSink *sink = data;
    if (!size || count > (IMAGE_MAX_BYTES - sink->written) / size) return 0;
    size_t bytes = size * count;
    if (fwrite(part, 1, bytes, sink->file) != bytes) return 0;
    if (sink->written < sizeof(sink->header))
        memcpy(sink->header + sink->written, part, MIN(bytes, sizeof(sink->header) - sink->written));
    sink->written += bytes;
    return bytes;
}

static bool read_stream(ImageSink *sink, GInputStream *stream, GCancellable *cancel)
{
    char buffer[64 * 1024];
    while (!g_cancellable_is_cancelled(cancel))
    {
        // 到达上限后最多再探一个字节，区分刚好读完和超限。
        size_t wanted = MIN(sizeof(buffer), IMAGE_MAX_BYTES - sink->written + 1);
        gssize size = g_input_stream_read(stream, buffer, wanted, cancel, NULL);
        if (size <= 0) return size == 0;
        if (!image_write(buffer, 1, (size_t)size, sink)) return false;
    }
    return false;
}

static char *download(ImageSink *sink, const char *uri)
{
    static gsize curl_ready;
    if (g_once_init_enter(&curl_ready))
    {
        CURLcode status = curl_global_init(CURL_GLOBAL_DEFAULT);
        g_once_init_leave(&curl_ready, status == CURLE_OK ? 1 : 2);
    }
    if (curl_ready != 1) return NULL;
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;
    curl_easy_setopt(curl, CURLOPT_URL, uri);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "DropShelf");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, REMOTE_IMAGE_CONNECT_TIMEOUT_MS);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, REMOTE_IMAGE_TIMEOUT_MS);
    // 连上了但一直不动（被墙、源站卡住）也尽快放弃，退回 PNG。
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, REMOTE_IMAGE_LOW_SPEED_BYTES);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, REMOTE_IMAGE_LOW_SPEED_TIME_SECONDS);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, image_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, sink);
    CURLcode result = curl_easy_perform(curl);
    long status = 0;
    if (result == CURLE_OK) curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    char *effective = NULL, *type = NULL;
    curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &effective);
    curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &type);
    char *name = NULL;
    bool error_page = type && (g_ascii_strncasecmp(type, "text/html", 9) == 0 ||
        g_ascii_strncasecmp(type, "application/json", 16) == 0);
    if (result == CURLE_OK && status >= 200 && status < 300 && status != 206 && sink->written && !error_page)
    {
        char *path = NULL;
        g_uri_split(effective ? effective : uri, G_URI_FLAGS_ENCODED_PATH, NULL, NULL, NULL, NULL, &path, NULL, NULL, NULL);
        const char *slash = path ? strrchr(path, '/') : NULL;
        if (slash && slash[1]) name = g_uri_unescape_string(slash + 1, "/");
        if (!name) name = g_strdup("image");
        g_free(path);
    }
    else log_info(L"拖入：下载网页图片失败（HTTP %ld，%lld 字节，%hs）", status, (long long)sink->written,
        curl_easy_strerror(result));
    curl_easy_cleanup(curl);
    return name;
}

static const struct
{
    const char *type;
    const char *extension;
} formats[] = {
    {"image/png", ".png"}, {"image/jpeg", ".jpg"}, {"image/jpeg", ".jpeg"}, {"image/webp", ".webp"},
    {"image/gif", ".gif"}, {"image/avif", ".avif"}, {"image/bmp", ".bmp"}, {"image/svg+xml", ".svg"},
    {"image/tiff", ".tif"}, {"image/tiff", ".tiff"}, {"image/vnd.microsoft.icon", ".ico"}, {"image/x-icon", ".ico"},
    {"image/jxl", ".jxl"}, {"image/heif", ".heif"}, {"image/heif", ".heic"}, {"image/heic", ".heic"}
};

bool drop_image_has_extension(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    for (size_t i = 0; i < G_N_ELEMENTS(formats); i++)
        if (g_ascii_strcasecmp(dot, formats[i].extension) == 0) return true;
    return false;
}

static wchar_t *image_name(char *name, const ImageSink *sink)
{
    // 不传文件名，避免后缀覆盖实际内容。仅看文件头，不解码整张图或动画。
    char *type = g_content_type_guess(NULL, sink->header, MIN(sink->written, sizeof(sink->header)), NULL);
    char *dot = strrchr(name, '.');
    const char *extension = NULL;
    for (size_t i = 0; i < G_N_ELEMENTS(formats); i++)
    {
        if (strcmp(type, formats[i].type) != 0) continue;
        if (!extension) extension = formats[i].extension;
        if (dot && g_ascii_strcasecmp(dot, formats[i].extension) == 0) extension = dot;
    }
    g_free(type);
    if (!extension) return NULL;
    char *full = NULL;
    if (extension != dot)
    {
        if (dot && drop_image_has_extension(name)) *dot = 0;
        full = g_strconcat(*name ? name : "image", extension, NULL);
    }
    const char *filename = full ? full : name;
    wchar_t *wide = wide_from_utf8(filename, strlen(filename));
    g_free(full);
    if (!wide) return NULL;
    StrList used = {0};
    wchar_t *safe = attachment_safe_name(wide, &used);
    strlist_clear(&used);
    free(wide);
    return safe;
}

wchar_t *drop_image_save(const wchar_t *directory, const char *source, GInputStream *stream, GCancellable *cancel)
{
    wchar_t *temp = path_join(directory, L"download.tmp");
    char *temporary = utf8_from_wide(temp, NULL);
    free(temp);
    if (!temporary) return NULL;
    ImageSink sink = { .file = fopen(temporary, "wbx") };
    if (!sink.file)
    {
        free(temporary);
        return NULL;
    }
    char *name = NULL;
    if (!stream) name = download(&sink, source);
    else if (read_stream(&sink, stream, cancel)) name = g_strdup(source);
    wchar_t *path = NULL;
    if (fclose(sink.file) == 0 && name && sink.written && !g_cancellable_is_cancelled(cancel))
    {
        wchar_t *safe = image_name(name, &sink);
        if (safe)
        {
            wchar_t *final = path_join(directory, safe);
            char *native = utf8_from_wide(final, NULL);
            if (native && rename(temporary, native) == 0) path = final;
            else free(final);
            free(native);
            free(safe);
        }
    }
    if (!path) remove(temporary);
    g_free(name);
    free(temporary);
    return path;
}
