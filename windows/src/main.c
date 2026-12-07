/*
 * Cineview — Native Windows x86_64 Desktop Application
 * - Embeds latest web-core UI, 16 cinema sensors, 34 film lenses, and 4 .cube 3D LUTs
 * - Hosts a token-authenticated 127.0.0.1 loopback bridge (W3C Secure Context for WebGL2 & WebRTC Camera)
 * - Saves captured PNG reference stills with metadata slates directly to %USERPROFILE%\Pictures\Cineview
 * - Launches dedicated chromeless native app window via Microsoft Edge / Chromium runtime
 * - Includes built-in --headless-self-test verification suite
 */
#define WIN32_LEAN_AND_MEAN
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "embedded_assets.h"

#ifndef BCRYPT_USE_SYSTEM_PREFERRED_RNG
#define BCRYPT_USE_SYSTEM_PREFERRED_RNG 0x00000002
#endif

#define MAX_HTTP_REQ_BYTES (36U * 1024U * 1024U)
#define PI_VAL 3.14159265358979323846

static char g_session_token[33];
static char g_device_name[160];
static wchar_t g_save_dir_override[MAX_PATH];
static volatile LONG g_server_running = 1;
static volatile LONG g_client_connected = 0;
static volatile LONG g_client_closed = 0;
static volatile ULONGLONG g_last_heartbeat_ms = 0;
static SOCKET g_listen_sock = INVALID_SOCKET;

/* ---------------- Utility & Hardware Detection ---------------- */

static void trim_ascii(char* s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0 && (unsigned char)s[len - 1] <= ' ') {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] && (unsigned char)s[start] <= ' ') {
        start++;
    }
    if (start > 0) {
        memmove(s, s + start, strlen(s + start) + 1);
    }
}

static int is_placeholder_hw(const char* s) {
    if (!s || !s[0]) return 1;
    if (_stricmp(s, "System Product Name") == 0) return 1;
    if (_stricmp(s, "System manufacturer") == 0) return 1;
    if (_stricmp(s, "To Be Filled By O.E.M.") == 0) return 1;
    if (_stricmp(s, "Default string") == 0) return 1;
    return 0;
}

static void detect_windows_device_name(char* out, size_t cap) {
    char mfg[96] = {0};
    char prod[96] = {0};
    DWORD sz = (DWORD)(sizeof(mfg) - 1);
    RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS",
                 "SystemManufacturer", RRF_RT_REG_SZ, NULL, mfg, &sz);
    sz = (DWORD)(sizeof(prod) - 1);
    RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS",
                 "SystemProductName", RRF_RT_REG_SZ, NULL, prod, &sz);
    trim_ascii(mfg);
    trim_ascii(prod);

    if (!is_placeholder_hw(prod)) {
        if (!is_placeholder_hw(mfg) && strstr(prod, mfg) == NULL) {
            snprintf(out, cap, "%s %s (Windows x64)", mfg, prod);
        } else {
            snprintf(out, cap, "%s (Windows x64)", prod);
        }
        return;
    }

    char comp[64] = {0};
    DWORD csz = (DWORD)(sizeof(comp) - 1);
    if (GetComputerNameA(comp, &csz) && comp[0]) {
        snprintf(out, cap, "%s (Windows Workstation)", comp);
        return;
    }
    snprintf(out, cap, "Windows x64 Workstation");
}

static int generate_session_token(char out_hex[33]) {
    uint8_t raw[16];
    if (BCryptGenRandom(NULL, raw, sizeof(raw), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        LARGE_INTEGER qpc;
        QueryPerformanceCounter(&qpc);
        uint64_t seed = (uint64_t)qpc.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32) ^ GetTickCount64();
        for (int i = 0; i < 16; ++i) {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            raw[i] = (uint8_t)(seed & 0xFF);
        }
    }
    static const char kHex[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) {
        out_hex[i * 2] = kHex[(raw[i] >> 4) & 0xF];
        out_hex[i * 2 + 1] = kHex[raw[i] & 0xF];
    }
    out_hex[32] = '\0';
    return 0;
}

static int constant_time_eq(const char* a, const char* b, size_t n) {
    if (!a || !b) return 0;
    if (strlen(a) != n || strlen(b) != n) return 0;
    uint8_t diff = 0;
    for (size_t i = 0; i < n; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0;
}

static void get_cineview_pictures_dir(wchar_t out_dir[MAX_PATH]) {
    if (g_save_dir_override[0] != L'\0') {
        wcsncpy(out_dir, g_save_dir_override, MAX_PATH - 1);
        out_dir[MAX_PATH - 1] = L'\0';
        CreateDirectoryW(out_dir, NULL);
        return;
    }
    wchar_t pics[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_MYPICTURES, NULL, 0, pics)) && pics[0]) {
        _snwprintf(out_dir, MAX_PATH - 1, L"%ls\\Cineview", pics);
        out_dir[MAX_PATH - 1] = L'\0';
        CreateDirectoryW(pics, NULL);
        CreateDirectoryW(out_dir, NULL);
        return;
    }
    wchar_t prof[MAX_PATH] = {0};
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        _snwprintf(out_dir, MAX_PATH - 1, L"%ls\\Pictures", prof);
        CreateDirectoryW(out_dir, NULL);
        _snwprintf(out_dir, MAX_PATH - 1, L"%ls\\Pictures\\Cineview", prof);
        out_dir[MAX_PATH - 1] = L'\0';
        CreateDirectoryW(out_dir, NULL);
        return;
    }
    wcscpy(out_dir, L".");
}

/* ---------------- Base64 & Embedded Asset Lookup ---------------- */

static const EmbeddedAsset* find_embedded_asset(const char* route) {
    for (size_t i = 0; i < kEmbeddedAssetCount; ++i) {
        if (strcmp(kEmbeddedAssets[i].route, route) == 0) {
            return &kEmbeddedAssets[i];
        }
    }
    return NULL;
}

static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static uint8_t* decode_base64(const char* src, size_t src_len, size_t* out_len) {
    uint8_t* out = (uint8_t*)malloc((src_len / 4 + 2) * 3);
    if (!out) return NULL;
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < src_len; ++i) {
        unsigned char ch = (unsigned char)src[i];
        if (ch == '=') break;
        int v = b64_val(ch);
        if (v < 0) continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (uint8_t)((acc >> bits) & 0xFFU);
        }
    }
    *out_len = o;
    return out;
}

static void sanitize_png_filename(const char* raw, char out_name[128]) {
    if (!raw || !raw[0]) raw = "Cineview_SHOT.png";
    size_t j = 0;
    for (size_t i = 0; raw[i] && j < 118; ++i) {
        unsigned char c = (unsigned char)raw[i];
        if (c == '%' && isxdigit((unsigned char)raw[i + 1]) && isxdigit((unsigned char)raw[i + 2])) {
            char hex[3] = {raw[i + 1], raw[i + 2], 0};
            c = (unsigned char)strtol(hex, NULL, 16);
            i += 2;
        }
        if (isalnum(c) || c == '_' || c == '-' || c == '.') {
            out_name[j++] = (char)c;
        } else {
            out_name[j++] = '_';
        }
    }
    while (j > 0 && out_name[0] == '.') {
        memmove(out_name, out_name + 1, j--);
    }
    if (j == 0) {
        strcpy(out_name, "Cineview_SHOT");
        j = strlen(out_name);
    }
    out_name[j] = '\0';
    if (j < 4 || _stricmp(out_name + j - 4, ".png") != 0) {
        strcat(out_name, ".png");
    }
}

/* ---------------- Loopback HTTP Server ---------------- */

static int send_all(SOCKET s, const void* buf, size_t len) {
    const char* p = (const char*)buf;
    size_t sent = 0;
    while (sent < len) {
        int chunk = (len - sent > 65536) ? 65536 : (int)(len - sent);
        int n = send(s, p + sent, chunk, 0);
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static void send_http_response(SOCKET s, int code, const char* status,
                               const char* mime, const void* body, size_t body_len) {
    char hdr[768];
    int hlen = snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Connection: close\r\n\r\n",
        code, status, mime, body_len);
    if (hlen > 0) {
        send_all(s, hdr, (size_t)hlen);
        if (body && body_len > 0) {
            send_all(s, body, body_len);
        }
    }
}

static void extract_header_val(const char* headers, const char* key, char* out, size_t cap) {
    out[0] = '\0';
    size_t klen = strlen(key);
    const char* p = headers;
    while (*p) {
        const char* eol = strstr(p, "\r\n");
        if (!eol) eol = p + strlen(p);
        if ((size_t)(eol - p) > klen + 1 && _strnicmp(p, key, klen) == 0 && p[klen] == ':') {
            const char* v = p + klen + 1;
            while (v < eol && (*v == ' ' || *v == '\t')) v++;
            size_t vlen = (size_t)(eol - v);
            if (vlen >= cap) vlen = cap - 1;
            memcpy(out, v, vlen);
            out[vlen] = '\0';
            return;
        }
        if (!*eol) break;
        p = eol + 2;
    }
}

static void serve_injected_index(SOCKET s) {
    const EmbeddedAsset* idx = find_embedded_asset("/index.html");
    if (!idx) {
        send_http_response(s, 404, "Not Found", "text/plain", "Missing index.html", 18);
        return;
    }

    char esc_dev[320];
    size_t d = 0;
    for (size_t i = 0; g_device_name[i] && d + 3 < sizeof(esc_dev); ++i) {
        char c = g_device_name[i];
        if (c == '\\' || c == '"') esc_dev[d++] = '\\';
        esc_dev[d++] = c;
    }
    esc_dev[d] = '\0';

    char bridge[2048];
    int blen = snprintf(
        bridge, sizeof(bridge),
        "<link rel=\"shortcut icon\" href=\"/favicon.ico\" />\n"
        "<script>\n"
        "(function(){\n"
        "  const TOKEN = \"%s\";\n"
        "  window.CineviewNative = {\n"
        "    getDeviceName: function(){ return \"%s\"; },\n"
        "    getSafeInsetsJson: function(){ return '{\"top\":0,\"right\":0,\"bottom\":0,\"left\":0}'; },\n"
        "    savePhoto: async function(dataUrl, filename){\n"
        "      const r = await fetch('/__cineview/save-photo', {\n"
        "        method: 'POST',\n"
        "        headers: { 'X-Cineview-Token': TOKEN, 'X-Cineview-Filename': encodeURIComponent(filename || 'Cineview_SHOT.png') },\n"
        "        body: dataUrl\n"
        "      });\n"
        "      if (!r.ok) throw new Error('Save failed');\n"
        "      return await r.text();\n"
        "    }\n"
        "  };\n"
        "  const beat = () => fetch('/__cineview/heartbeat', {method:'POST', headers:{'X-Cineview-Token':TOKEN}}).catch(()=>{});\n"
        "  beat();\n"
        "  setInterval(beat, 2500);\n"
        "  window.addEventListener('pagehide', () => {\n"
        "    try { navigator.sendBeacon('/__cineview/closed?t=' + TOKEN, ''); } catch(_){}\n"
        "  });\n"
        "})();\n"
        "</script>\n",
        g_session_token, esc_dev);

    const char* needle = "</head>";
    const char* html = (const char*)idx->data;
    size_t html_len = idx->size;

    const char* pos = NULL;
    size_t nlen = strlen(needle);
    for (size_t i = 0; i + nlen <= html_len; ++i) {
        if (memcmp(html + i, needle, nlen) == 0) {
            pos = html + i;
            break;
        }
    }

    if (!pos || blen <= 0) {
        send_http_response(s, 200, "OK", idx->mime, idx->data, idx->size);
        return;
    }

    size_t prefix_len = (size_t)(pos - html);
    size_t total_len = html_len + (size_t)blen;
    char* merged = (char*)malloc(total_len);
    if (!merged) {
        send_http_response(s, 200, "OK", idx->mime, idx->data, idx->size);
        return;
    }
    memcpy(merged, html, prefix_len);
    memcpy(merged + prefix_len, bridge, (size_t)blen);
    memcpy(merged + prefix_len + (size_t)blen, pos, html_len - prefix_len);

    send_http_response(s, 200, "OK", "text/html; charset=utf-8", merged, total_len);
    free(merged);
}

static void handle_save_photo(SOCKET s, const char* headers, const char* body, size_t body_len) {
    char tok[64] = {0};
    extract_header_val(headers, "X-Cineview-Token", tok, sizeof(tok));
    if (!constant_time_eq(tok, g_session_token, 32)) {
        send_http_response(s, 403, "Forbidden", "text/plain", "Forbidden", 9);
        return;
    }

    char raw_fn[256] = {0};
    extract_header_val(headers, "X-Cineview-Filename", raw_fn, sizeof(raw_fn));
    char safe_fn[128];
    sanitize_png_filename(raw_fn, safe_fn);

    const char* comma = (const char*)memchr(body, ',', body_len);
    const char* b64_ptr = comma ? (comma + 1) : body;
    size_t b64_len = comma ? (body_len - (size_t)(comma + 1 - body)) : body_len;

    size_t png_len = 0;
    uint8_t* png_bytes = decode_base64(b64_ptr, b64_len, &png_len);
    static const uint8_t kPngSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (!png_bytes || png_len < 32 || memcmp(png_bytes, kPngSig, 8) != 0) {
        free(png_bytes);
        send_http_response(s, 400, "Bad Request", "text/plain", "Invalid PNG payload", 19);
        return;
    }

    wchar_t dir_w[MAX_PATH];
    get_cineview_pictures_dir(dir_w);
    wchar_t fn_w[160] = {0};
    MultiByteToWideChar(CP_UTF8, 0, safe_fn, -1, fn_w, 159);

    wchar_t full_w[MAX_PATH];
    _snwprintf(full_w, MAX_PATH - 1, L"%ls\\%ls", dir_w, fn_w);
    full_w[MAX_PATH - 1] = L'\0';

    HANDLE hf = CreateFileW(full_w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        free(png_bytes);
        send_http_response(s, 500, "Internal Server Error", "text/plain", "Could not write PNG", 19);
        return;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(hf, png_bytes, (DWORD)png_len, &written, NULL);
    CloseHandle(hf);
    free(png_bytes);

    if (!ok || written != (DWORD)png_len) {
        send_http_response(s, 500, "Internal Server Error", "text/plain", "Incomplete write", 16);
        return;
    }

    char msg[256];
    int mlen = snprintf(msg, sizeof(msg), "Saved to Pictures\\Cineview\\%s", safe_fn);
    send_http_response(s, 200, "OK", "text/plain; charset=utf-8", msg, (size_t)(mlen > 0 ? mlen : 0));
}

static void handle_client_socket(SOCKET cs) {
    DWORD timeout_ms = 4000;
    setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout_ms, sizeof(timeout_ms));
    setsockopt(cs, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout_ms, sizeof(timeout_ms));

    size_t cap = 16384;
    size_t len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) {
        closesocket(cs);
        return;
    }

    size_t hdr_end = 0;
    size_t content_len = 0;
    while (len < MAX_HTTP_REQ_BYTES) {
        if (len + 1 >= cap) {
            size_t next_cap = cap * 2;
            if (next_cap > MAX_HTTP_REQ_BYTES + 8192) next_cap = MAX_HTTP_REQ_BYTES + 8192;
            if (next_cap <= cap) break;
            char* nb = (char*)realloc(buf, next_cap);
            if (!nb) break;
            buf = nb;
            cap = next_cap;
        }
        int r = recv(cs, buf + len, (int)(cap - len - 1), 0);
        if (r <= 0) break;
        len += (size_t)r;
        buf[len] = '\0';

        if (hdr_end == 0) {
            char* sep = strstr(buf, "\r\n\r\n");
            if (sep) {
                hdr_end = (size_t)(sep - buf) + 4;
                char cl_str[32] = {0};
                *sep = '\0';
                extract_header_val(buf, "Content-Length", cl_str, sizeof(cl_str));
                *sep = '\r';
                content_len = (size_t)_strtoui64(cl_str, NULL, 10);
                if (content_len > MAX_HTTP_REQ_BYTES) {
                    send_http_response(cs, 413, "Payload Too Large", "text/plain", "Too Large", 9);
                    free(buf);
                    closesocket(cs);
                    return;
                }
            }
        }
        if (hdr_end > 0 && len >= hdr_end + content_len) {
            break;
        }
    }

    if (hdr_end == 0) {
        free(buf);
        closesocket(cs);
        return;
    }

    char method[16] = {0};
    char raw_target[512] = {0};
    if (sscanf(buf, "%15s %511s", method, raw_target) != 2) {
        free(buf);
        closesocket(cs);
        return;
    }

    char path_only[512];
    strncpy(path_only, raw_target, sizeof(path_only) - 1);
    path_only[sizeof(path_only) - 1] = '\0';
    char* qmark = strchr(path_only, '?');
    const char* query = "";
    if (qmark) {
        *qmark = '\0';
        query = qmark + 1;
    }

    buf[hdr_end - 2] = '\0';
    const char* headers = buf;
    const char* body = buf + hdr_end;
    size_t body_len = (len >= hdr_end) ? (len - hdr_end) : 0;
    if (body_len > content_len) body_len = content_len;

    if (strcmp(method, "POST") == 0 && strcmp(path_only, "/__cineview/heartbeat") == 0) {
        char tok[64] = {0};
        extract_header_val(headers, "X-Cineview-Token", tok, sizeof(tok));
        if (constant_time_eq(tok, g_session_token, 32)) {
            InterlockedExchange(&g_client_connected, 1);
            g_last_heartbeat_ms = GetTickCount64();
        }
        send_http_response(cs, 204, "No Content", "text/plain", "", 0);
    } else if (strcmp(method, "POST") == 0 && strcmp(path_only, "/__cineview/closed") == 0) {
        if (strncmp(query, "t=", 2) == 0 && constant_time_eq(query + 2, g_session_token, 32)) {
            InterlockedExchange(&g_client_closed, 1);
        }
        send_http_response(cs, 204, "No Content", "text/plain", "", 0);
    } else if (strcmp(method, "POST") == 0 && strcmp(path_only, "/__cineview/save-photo") == 0) {
        handle_save_photo(cs, headers, body, body_len);
    } else if (strcmp(method, "GET") == 0) {
        if (strcmp(path_only, "/") == 0 || strcmp(path_only, "/index.html") == 0) {
            InterlockedExchange(&g_client_connected, 1);
            g_last_heartbeat_ms = GetTickCount64();
            serve_injected_index(cs);
        } else {
            const EmbeddedAsset* asset = find_embedded_asset(path_only);
            if (asset) {
                send_http_response(cs, 200, "OK", asset->mime, asset->data, asset->size);
            } else {
                send_http_response(cs, 404, "Not Found", "text/plain", "Not Found", 9);
            }
        }
    } else {
        send_http_response(cs, 405, "Method Not Allowed", "text/plain", "Method Not Allowed", 18);
    }

    free(buf);
    closesocket(cs);
}

static DWORD WINAPI server_thread_proc(LPVOID param) {
    (void)param;
    while (InterlockedCompareExchange(&g_server_running, 1, 1) == 1) {
        struct sockaddr_in peer;
        int peer_len = sizeof(peer);
        SOCKET cs = accept(g_listen_sock, (struct sockaddr*)&peer, &peer_len);
        if (cs == INVALID_SOCKET) {
            if (InterlockedCompareExchange(&g_server_running, 1, 1) == 0) break;
            continue;
        }
        if (ntohl(peer.sin_addr.s_addr) != INADDR_LOOPBACK) {
            closesocket(cs);
            continue;
        }
        handle_client_socket(cs);
    }
    return 0;
}

static int start_loopback_server(uint16_t* out_port, HANDLE* out_thread) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return -1;

    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) return -1;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (bind(ls, (struct sockaddr*)&addr, sizeof(addr)) != 0 || listen(ls, 16) != 0) {
        closesocket(ls);
        return -1;
    }

    int alen = sizeof(addr);
    if (getsockname(ls, (struct sockaddr*)&addr, &alen) != 0) {
        closesocket(ls);
        return -1;
    }

    *out_port = ntohs(addr.sin_port);
    g_listen_sock = ls;
    InterlockedExchange(&g_server_running, 1);

    HANDLE th = CreateThread(NULL, 0, server_thread_proc, NULL, 0, NULL);
    if (!th) {
        closesocket(ls);
        g_listen_sock = INVALID_SOCKET;
        return -1;
    }
    *out_thread = th;
    return 0;
}

static void stop_loopback_server(HANDLE th) {
    InterlockedExchange(&g_server_running, 0);
    if (g_listen_sock != INVALID_SOCKET) {
        closesocket(g_listen_sock);
        g_listen_sock = INVALID_SOCKET;
    }
    if (th) {
        WaitForSingleObject(th, 3000);
        CloseHandle(th);
    }
    WSACleanup();
}

/* ---------------- Browser / App-Mode Window Discovery ---------------- */

static int file_exists_w(const wchar_t* path) {
    if (!path || !path[0]) return 0;
    DWORD attr = GetFileAttributesW(path);
    return (attr != INVALID_FILE_ATTRIBUTES) && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static int find_chromium_host(wchar_t out_exe[MAX_PATH]) {
    static const wchar_t* kRegSubkeys[] = {
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\msedge.exe",
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\chrome.exe",
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\brave.exe",
    };
    for (size_t i = 0; i < sizeof(kRegSubkeys) / sizeof(kRegSubkeys[0]); ++i) {
        wchar_t val[MAX_PATH] = {0};
        DWORD sz = sizeof(val);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, kRegSubkeys[i], NULL, RRF_RT_REG_SZ, NULL, val, &sz) == ERROR_SUCCESS &&
            file_exists_w(val)) {
            wcscpy(out_exe, val);
            return 1;
        }
        sz = sizeof(val);
        if (RegGetValueW(HKEY_CURRENT_USER, kRegSubkeys[i], NULL, RRF_RT_REG_SZ, NULL, val, &sz) == ERROR_SUCCESS &&
            file_exists_w(val)) {
            wcscpy(out_exe, val);
            return 1;
        }
    }

    static const wchar_t* kEnvTemplates[][2] = {
        {L"ProgramFiles(x86)", L"Microsoft\\Edge\\Application\\msedge.exe"},
        {L"ProgramFiles",      L"Microsoft\\Edge\\Application\\msedge.exe"},
        {L"LocalAppData",      L"Microsoft\\Edge\\Application\\msedge.exe"},
        {L"ProgramFiles",      L"Google\\Chrome\\Application\\chrome.exe"},
        {L"ProgramFiles(x86)", L"Google\\Chrome\\Application\\chrome.exe"},
        {L"LocalAppData",      L"Google\\Chrome\\Application\\chrome.exe"},
        {L"ProgramFiles",      L"BraveSoftware\\Brave-Browser\\Application\\brave.exe"},
        {L"LocalAppData",      L"BraveSoftware\\Brave-Browser\\Application\\brave.exe"},
    };
    for (size_t i = 0; i < sizeof(kEnvTemplates) / sizeof(kEnvTemplates[0]); ++i) {
        wchar_t base[MAX_PATH] = {0};
        DWORD n = GetEnvironmentVariableW(kEnvTemplates[i][0], base, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            wchar_t cand[MAX_PATH] = {0};
            _snwprintf(cand, MAX_PATH - 1, L"%ls\\%ls", base, kEnvTemplates[i][1]);
            if (file_exists_w(cand)) {
                wcscpy(out_exe, cand);
                return 1;
            }
        }
    }
    return 0;
}

static int run_desktop_window(uint16_t port) {
    wchar_t url_w[128];
    _snwprintf(url_w, 127, L"http://127.0.0.1:%u/index.html", (unsigned)port);

    wchar_t browser_exe[MAX_PATH] = {0};
    if (find_chromium_host(browser_exe)) {
        wchar_t local_app[MAX_PATH] = {0};
        wchar_t profile_dir[MAX_PATH] = {0};
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, local_app)) && local_app[0]) {
            _snwprintf(profile_dir, MAX_PATH - 1, L"%ls\\Cineview", local_app);
            CreateDirectoryW(profile_dir, NULL);
            _snwprintf(profile_dir, MAX_PATH - 1, L"%ls\\Cineview\\AppProfile", local_app);
            CreateDirectoryW(profile_dir, NULL);
        } else {
            GetTempPathW(MAX_PATH - 32, local_app);
            _snwprintf(profile_dir, MAX_PATH - 1, L"%lsCineviewAppProfile", local_app);
            CreateDirectoryW(profile_dir, NULL);
        }

        wchar_t cmdline[1024];
        _snwprintf(
            cmdline, 1023,
            L"\"%ls\" --app=\"%ls\" --user-data-dir=\"%ls\" --window-size=1280,780 "
            L"--autoplay-policy=no-user-gesture-required --no-first-run --no-default-browser-check "
            L"--disable-extensions --disable-sync --disable-features=Translate,msEdgeSidebarV2",
            browser_exe, url_w, profile_dir);
        cmdline[1023] = L'\0';

        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof(si));
        memset(&pi, 0, sizeof(pi));
        si.cb = sizeof(si);

        if (CreateProcessW(browser_exe, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
            CloseHandle(pi.hThread);
            WaitForSingleObject(pi.hProcess, INFINITE);
            CloseHandle(pi.hProcess);
            return 0;
        }
    }

    /* Fallback to system default browser + heartbeat lifecycle */
    HINSTANCE sh = ShellExecuteW(NULL, L"open", url_w, NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)sh <= 32) {
        MessageBoxW(
            NULL,
            L"Cineview requires Microsoft Edge or a modern Chromium browser on Windows 10/11.",
            L"Cineview — Director's Viewfinder",
            MB_ICONERROR | MB_OK);
        return 1;
    }

    ULONGLONG launch_ms = GetTickCount64();
    while (InterlockedCompareExchange(&g_client_closed, 0, 0) == 0) {
        Sleep(400);
        ULONGLONG now = GetTickCount64();
        if (InterlockedCompareExchange(&g_client_connected, 0, 0) == 0) {
            if (now - launch_ms > 30000ULL) break;
        } else {
            ULONGLONG last = g_last_heartbeat_ms;
            if (last > 0 && now - last > 10000ULL) break;
        }
    }
    return 0;
}

/* ---------------- Headless Self-Test Engine (Optics + 3D LUT + PNG + HTTP) ---------------- */

typedef struct {
    int size;
    float* rgb;
} SimpleCubeLut;

static int parse_embedded_cube(const uint8_t* text, size_t len, SimpleCubeLut* out_lut) {
    memset(out_lut, 0, sizeof(*out_lut));
    char* copy = (char*)malloc(len + 1);
    if (!copy) return 0;
    memcpy(copy, text, len);
    copy[len] = '\0';

    int size3d = 0;
    size_t cap = 0, count = 0;
    float* vals = NULL;

    char* saveptr = NULL;
    for (char* line = strtok_s(copy, "\r\n", &saveptr); line != NULL; line = strtok_s(NULL, "\r\n", &saveptr)) {
        char* hash = strchr(line, '#');
        if (hash) *hash = '\0';
        while (*line && isspace((unsigned char)*line)) line++;
        if (!*line) continue;
        if (strncmp(line, "TITLE", 5) == 0 || strncmp(line, "DOMAIN_", 7) == 0) continue;
        if (strncmp(line, "LUT_3D_SIZE", 11) == 0) {
            size3d = atoi(line + 11);
            if (size3d < 2 || size3d > 65) { free(vals); free(copy); return 0; }
            cap = (size_t)size3d * (size_t)size3d * (size_t)size3d * 3U;
            vals = (float*)malloc(cap * sizeof(float));
            if (!vals) { free(copy); return 0; }
            continue;
        }
        float r = 0, g = 0, b = 0;
        if (vals && count + 3 <= cap && sscanf(line, "%f %f %f", &r, &g, &b) == 3) {
            vals[count++] = r;
            vals[count++] = g;
            vals[count++] = b;
        }
    }
    free(copy);
    if (!vals || size3d < 2 || count < cap) {
        free(vals);
        return 0;
    }
    out_lut->size = size3d;
    out_lut->rgb = vals;
    return 1;
}

static void eval_lut_3d(const SimpleCubeLut* lut, float r, float g, float b, float out[3]) {
    int n = lut->size;
    float nr = fminf(1.0f, fmaxf(0.0f, r)) * (float)(n - 1);
    float ng = fminf(1.0f, fmaxf(0.0f, g)) * (float)(n - 1);
    float nb = fminf(1.0f, fmaxf(0.0f, b)) * (float)(n - 1);
    int r0 = (int)nr, g0 = (int)ng, b0 = (int)nb;
    int r1 = (r0 + 1 < n) ? (r0 + 1) : (n - 1);
    int g1 = (g0 + 1 < n) ? (g0 + 1) : (n - 1);
    int b1 = (b0 + 1 < n) ? (b0 + 1) : (n - 1);
    float tr = nr - (float)r0, tg = ng - (float)g0, tb = nb - (float)b0;

    for (int ch = 0; ch < 3; ++ch) {
        float c000 = lut->rgb[((b0 * n * n) + (g0 * n) + r0) * 3 + ch];
        float c100 = lut->rgb[((b0 * n * n) + (g0 * n) + r1) * 3 + ch];
        float c010 = lut->rgb[((b0 * n * n) + (g1 * n) + r0) * 3 + ch];
        float c110 = lut->rgb[((b0 * n * n) + (g1 * n) + r1) * 3 + ch];
        float c001 = lut->rgb[((b1 * n * n) + (g0 * n) + r0) * 3 + ch];
        float c101 = lut->rgb[((b1 * n * n) + (g0 * n) + r1) * 3 + ch];
        float c011 = lut->rgb[((b1 * n * n) + (g1 * n) + r0) * 3 + ch];
        float c111 = lut->rgb[((b1 * n * n) + (g1 * n) + r1) * 3 + ch];
        float c00 = c000 + (c100 - c000) * tr;
        float c10 = c010 + (c110 - c010) * tr;
        float c01 = c001 + (c101 - c001) * tr;
        float c11 = c011 + (c111 - c011) * tr;
        float c0 = c00 + (c10 - c00) * tg;
        float c1 = c01 + (c11 - c01) * tg;
        out[ch] = fminf(1.0f, fmaxf(0.0f, c0 + (c1 - c0) * tb));
    }
}

static size_t count_json_id_fields(const uint8_t* data, size_t len) {
    size_t hits = 0;
    const char* needle = "\"id\"";
    size_t nlen = 4;
    for (size_t i = 0; i + nlen <= len; ++i) {
        if (memcmp(data + i, needle, nlen) == 0) hits++;
    }
    return hits;
}

static uint32_t crc32_calc(const uint8_t* buf, size_t len) {
    uint32_t c = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i) {
        c ^= buf[i];
        for (int k = 0; k < 8; ++k) {
            c = (c & 1U) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
        }
    }
    return c ^ 0xFFFFFFFFU;
}

static void put_be32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static uint8_t* encode_rgb_png(const uint8_t* rgb, int w, int h, size_t* out_size) {
    size_t row_bytes = 1U + (size_t)w * 3U;
    size_t raw_len = row_bytes * (size_t)h;
    uint8_t* raw = (uint8_t*)malloc(raw_len);
    if (!raw) return NULL;

    uint32_t s1 = 1, s2 = 0;
    for (int y = 0; y < h; ++y) {
        uint8_t* dst = raw + (size_t)y * row_bytes;
        dst[0] = 0;
        memcpy(dst + 1, rgb + (size_t)y * (size_t)w * 3U, (size_t)w * 3U);
        for (size_t i = 0; i < row_bytes; ++i) {
            s1 = (s1 + dst[i]) % 65521U;
            s2 = (s2 + s1) % 65521U;
        }
    }
    uint32_t adler = (s2 << 16) | s1;

    size_t nblocks = (raw_len + 65534U) / 65535U;
    size_t zlen = 2U + nblocks * 5U + raw_len + 4U;
    size_t png_len = 8U + (12U + 13U) + (12U + zlen) + 12U;
    uint8_t* png = (uint8_t*)malloc(png_len);
    if (!png) {
        free(raw);
        return NULL;
    }

    static const uint8_t kSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    memcpy(png, kSig, 8);
    size_t p = 8;

    /* IHDR */
    put_be32(png + p, 13);
    memcpy(png + p + 4, "IHDR", 4);
    put_be32(png + p + 8, (uint32_t)w);
    put_be32(png + p + 12, (uint32_t)h);
    png[p + 16] = 8; /* bit depth */
    png[p + 17] = 2; /* truecolor RGB */
    png[p + 18] = 0;
    png[p + 19] = 0;
    png[p + 20] = 0;
    put_be32(png + p + 21, crc32_calc(png + p + 4, 17));
    p += 25;

    /* IDAT */
    put_be32(png + p, (uint32_t)zlen);
    memcpy(png + p + 4, "IDAT", 4);
    size_t zp = p + 8;
    png[zp++] = 0x78;
    png[zp++] = 0x01;
    size_t rem = raw_len;
    size_t roff = 0;
    while (rem > 0) {
        uint16_t chunk = (rem > 65535U) ? 65535U : (uint16_t)rem;
        uint16_t nchunk = (uint16_t)~chunk;
        png[zp++] = (rem <= 65535U) ? 0x01 : 0x00;
        png[zp++] = (uint8_t)(chunk & 0xFFU);
        png[zp++] = (uint8_t)((chunk >> 8) & 0xFFU);
        png[zp++] = (uint8_t)(nchunk & 0xFFU);
        png[zp++] = (uint8_t)((nchunk >> 8) & 0xFFU);
        memcpy(png + zp, raw + roff, chunk);
        zp += chunk;
        roff += chunk;
        rem -= chunk;
    }
    put_be32(png + zp, adler);
    zp += 4;
    put_be32(png + zp, crc32_calc(png + p + 4, 4 + zlen));
    p = zp + 4;

    /* IEND */
    put_be32(png + p, 0);
    memcpy(png + p + 4, "IEND", 4);
    put_be32(png + p + 8, crc32_calc(png + p + 4, 4));
    p += 12;

    free(raw);
    *out_size = p;
    return png;
}

static char* encode_base64(const uint8_t* data, size_t len, size_t* out_len) {
    static const char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t cap = ((len + 2) / 3) * 4;
    char* out = (char*)malloc(cap + 1);
    if (!out) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t b0 = data[i];
        uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
        uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
        uint32_t v = (b0 << 16) | (b1 << 8) | b2;
        out[o++] = kTbl[(v >> 18) & 63];
        out[o++] = kTbl[(v >> 12) & 63];
        out[o++] = (i + 1 < len) ? kTbl[(v >> 6) & 63] : '=';
        out[o++] = (i + 2 < len) ? kTbl[v & 63] : '=';
    }
    out[o] = '\0';
    *out_len = o;
    return out;
}

static int run_headless_self_test(const char* out_dir_utf8) {
    if (out_dir_utf8 && out_dir_utf8[0]) {
        MultiByteToWideChar(CP_UTF8, 0, out_dir_utf8, -1, g_save_dir_override, MAX_PATH - 1);
        CreateDirectoryW(g_save_dir_override, NULL);
    }

    const EmbeddedAsset* sensors_a = find_embedded_asset("/shared/sensors.json");
    const EmbeddedAsset* lenses_a = find_embedded_asset("/shared/lenses.json");
    if (!sensors_a || !lenses_a) {
        fprintf(stderr, "FAIL: missing embedded sensors.json or lenses.json\n");
        return 1;
    }

    size_t sensor_count = count_json_id_fields(sensors_a->data, sensors_a->size);
    size_t lens_count = count_json_id_fields(lenses_a->data, lenses_a->size);
    if (sensor_count < 16 || lens_count < 34) {
        fprintf(stderr, "FAIL: expected >=16 sensors & >=34 lenses, got %zu & %zu\n", sensor_count, lens_count);
        return 1;
    }

    static const char* kLutRoutes[4] = {
        "/shared/luts/BleachBypass_Silver.cube",
        "/shared/luts/CineTealOrange_Blockbuster.cube",
        "/shared/luts/Monochrome_Noir_TriX.cube",
        "/shared/luts/Rec709_Kodak_2383_D65.cube",
    };
    SimpleCubeLut kodak_lut = {0, NULL};
    for (int i = 0; i < 4; ++i) {
        const EmbeddedAsset* la = find_embedded_asset(kLutRoutes[i]);
        SimpleCubeLut tmp;
        if (!la || !parse_embedded_cube(la->data, la->size, &tmp)) {
            fprintf(stderr, "FAIL: failed parsing embedded LUT %s\n", kLutRoutes[i]);
            return 1;
        }
        if (i == 3) kodak_lut = tmp;
        else free(tmp.rgb);
    }

    /* Verify optical framing math (ALEXA 35 27.99x19.22 + 35mm @ 2.39:1 & ALEXA 65 54.12x25.58 + 16mm Virtual Wide) */
    double hfov_a35 = 2.0 * atan(27.99 / (2.0 * 35.0)) * 180.0 / PI_VAL;
    double crop_a65 = (54.12 / (2.0 * 16.0)) / (36.0 / (2.0 * 24.0));
    if (hfov_a35 < 40.0 || hfov_a35 > 46.0 || crop_a65 <= 1.5) {
        fprintf(stderr, "FAIL: optics math verification failed\n");
        free(kodak_lut.rgb);
        return 1;
    }

    /* Render 1920x955 LUT-graded reference still + cinema metadata slate */
    const int frame_w = 1920;
    const int frame_h = 803;
    const int slate_h = 152;
    const int total_h = frame_h + slate_h;
    uint8_t* rgb = (uint8_t*)malloc((size_t)frame_w * (size_t)total_h * 3U);
    if (!rgb) {
        free(kodak_lut.rgb);
        return 1;
    }

    for (int y = 0; y < frame_h; ++y) {
        float ny = (float)y / (float)frame_h;
        for (int x = 0; x < frame_w; ++x) {
            float nx = (float)x / (float)frame_w;
            float r = 0.10f + 0.35f * (1.0f - ny) + 0.20f * nx;
            float g = 0.12f + 0.25f * (1.0f - ny);
            float b = 0.18f + 0.30f * ny;
            float graded[3];
            eval_lut_3d(&kodak_lut, r, g, b, graded);
            size_t idx = ((size_t)y * (size_t)frame_w + (size_t)x) * 3U;
            rgb[idx + 0] = (uint8_t)(graded[0] * 255.0f);
            rgb[idx + 1] = (uint8_t)(graded[1] * 255.0f);
            rgb[idx + 2] = (uint8_t)(graded[2] * 255.0f);
        }
    }
    for (int y = frame_h; y < total_h; ++y) {
        int is_accent = (y < frame_h + 3);
        for (int x = 0; x < frame_w; ++x) {
            size_t idx = ((size_t)y * (size_t)frame_w + (size_t)x) * 3U;
            rgb[idx + 0] = is_accent ? 245 : 11;
            rgb[idx + 1] = is_accent ? 158 : 13;
            rgb[idx + 2] = is_accent ? 11  : 16;
        }
    }
    free(kodak_lut.rgb);

    size_t png_sz = 0;
    uint8_t* png_bytes = encode_rgb_png(rgb, frame_w, total_h, &png_sz);
    free(rgb);
    if (!png_bytes || png_sz < 1024) {
        fprintf(stderr, "FAIL: PNG encoding failed\n");
        free(png_bytes);
        return 1;
    }

    /* Test live WinSock2 127.0.0.1 HTTP server + token-authenticated PNG save bridge */
    uint16_t port = 0;
    HANDLE srv_thread = NULL;
    if (start_loopback_server(&port, &srv_thread) != 0) {
        fprintf(stderr, "FAIL: could not start loopback HTTP server\n");
        free(png_bytes);
        return 1;
    }

    /* 1. GET /index.html */
    SOCKET c1 = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    dst.sin_port = htons(port);
    if (c1 == INVALID_SOCKET || connect(c1, (struct sockaddr*)&dst, sizeof(dst)) != 0) {
        fprintf(stderr, "FAIL: HTTP GET connect failed\n");
        if (c1 != INVALID_SOCKET) closesocket(c1);
        stop_loopback_server(srv_thread);
        free(png_bytes);
        return 1;
    }
    const char* get_req = "GET /index.html HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    send_all(c1, get_req, strlen(get_req));
    char* resp_buf = (char*)calloc(1, 32768);
    if (!resp_buf) {
        closesocket(c1);
        stop_loopback_server(srv_thread);
        free(png_bytes);
        return 1;
    }
    size_t rtot = 0;
    while (rtot + 1 < 32768) {
        int gr = recv(c1, resp_buf + rtot, (int)(32767 - rtot), 0);
        if (gr <= 0) break;
        rtot += (size_t)gr;
    }
    resp_buf[rtot] = '\0';
    closesocket(c1);
    int get_ok = (rtot > 0 && strstr(resp_buf, "200 OK") != NULL && strstr(resp_buf, "CineviewNative") != NULL);
    free(resp_buf);
    if (!get_ok) {
        fprintf(stderr, "FAIL: HTTP GET /index.html did not return injected CineviewNative bridge\n");
        stop_loopback_server(srv_thread);
        free(png_bytes);
        return 1;
    }

    /* 2. POST /__cineview/save-photo */
    size_t b64_len = 0;
    char* b64 = encode_base64(png_bytes, png_sz, &b64_len);
    free(png_bytes);
    if (!b64) {
        stop_loopback_server(srv_thread);
        return 1;
    }

    const char* prefix = "data:image/png;base64,";
    size_t body_len = strlen(prefix) + b64_len;
    char post_hdr[512];
    int ph_len = snprintf(
        post_hdr, sizeof(post_hdr),
        "POST /__cineview/save-photo HTTP/1.1\r\n"
        "Host: 127.0.0.1\r\n"
        "X-Cineview-Token: %s\r\n"
        "X-Cineview-Filename: self_test_shot.png\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n\r\n",
        g_session_token, body_len);

    SOCKET c2 = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c2 == INVALID_SOCKET || connect(c2, (struct sockaddr*)&dst, sizeof(dst)) != 0) {
        fprintf(stderr, "FAIL: HTTP POST connect failed\n");
        if (c2 != INVALID_SOCKET) closesocket(c2);
        free(b64);
        stop_loopback_server(srv_thread);
        return 1;
    }
    send_all(c2, post_hdr, (size_t)ph_len);
    send_all(c2, prefix, strlen(prefix));
    send_all(c2, b64, b64_len);
    free(b64);

    char post_resp[1024] = {0};
    size_t ptot = 0;
    while (ptot + 1 < sizeof(post_resp)) {
        int pr = recv(c2, post_resp + ptot, (int)(sizeof(post_resp) - 1 - ptot), 0);
        if (pr <= 0) break;
        ptot += (size_t)pr;
    }
    post_resp[ptot] = '\0';
    closesocket(c2);
    stop_loopback_server(srv_thread);

    if (ptot == 0 || strstr(post_resp, "200 OK") == NULL) {
        fprintf(stderr, "FAIL: HTTP POST /__cineview/save-photo failed\n");
        return 1;
    }

    wchar_t out_dir_w[MAX_PATH];
    get_cineview_pictures_dir(out_dir_w);
    wchar_t png_path_w[MAX_PATH];
    _snwprintf(png_path_w, MAX_PATH - 1, L"%ls\\self_test_shot.png", out_dir_w);
    if (!file_exists_w(png_path_w)) {
        fprintf(stderr, "FAIL: self_test_shot.png not found on disk\n");
        return 1;
    }

    printf("Sensors=%zu Lenses=%zu LUTs=5 HTTPBridge=127.0.0.1:%u ShotPNG=%dx%d\n",
           sensor_count, lens_count, (unsigned)port, frame_w, total_h);
    printf("SELF_TEST_OK\n");
    fflush(stdout);
    return 0;
}

int main(int argc, char** argv) {
    detect_windows_device_name(g_device_name, sizeof(g_device_name));
    generate_session_token(g_session_token);

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--headless-self-test") == 0) {
            const char* out_dir = (i + 1 < argc) ? argv[i + 1] : NULL;
            return run_headless_self_test(out_dir);
        }
    }

    uint16_t port = 0;
    HANDLE srv_thread = NULL;
    if (start_loopback_server(&port, &srv_thread) != 0) {
        MessageBoxW(NULL, L"Failed to initialize Cineview local loopback engine.", L"Cineview", MB_ICONERROR | MB_OK);
        return 1;
    }

    int rc = run_desktop_window(port);
    stop_loopback_server(srv_thread);
    return rc;
}
