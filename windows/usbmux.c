/*
 * Minimal usbmuxd client. On Windows the Apple Mobile Device Service (installed
 * with iTunes / Apple Devices) listens on 127.0.0.1:27015. A "Connect" message
 * turns the socket into a raw TCP tunnel to a port on the iPhone.
 */
#include "usbmux.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define USBMUX_PORT 27015
#define PLIST_MESSAGE 8

#pragma pack(push, 1)
typedef struct {
    uint32_t length;   /* header + payload */
    uint32_t version;  /* 1 = plist protocol */
    uint32_t message;  /* 8 = plist */
    uint32_t tag;
} mux_header;
#pragma pack(pop)

static const char *PLIST_HEAD =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
    "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
    "<plist version=\"1.0\"><dict>"
    "<key>ClientVersionString</key><string>iphone-mirror</string>"
    "<key>ProgName</key><string>iphone-mirror</string>"
    "<key>kLibUSBMuxVersion</key><integer>3</integer>";
static const char *PLIST_TAIL = "</dict></plist>\n";

int net_init(void) {
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0 ? 0 : -1;
}

SOCKET tcp_connect(const char *host, int port) {
    struct addrinfo hints = {0}, *res = NULL;
    char port_str[16];
    snprintf(port_str, sizeof port_str, "%d", port);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) return INVALID_SOCKET;
    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s != INVALID_SOCKET && connect(s, res->ai_addr, (int)res->ai_addrlen) != 0) {
        closesocket(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (s != INVALID_SOCKET) {
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
        int rcvbuf = 4 * 1024 * 1024;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&rcvbuf, sizeof rcvbuf);
    }
    return s;
}

int recv_all(SOCKET s, void *buf, int len) {
    char *p = (char *)buf;
    while (len > 0) {
        int n = recv(s, p, len, 0);
        if (n <= 0) return -1;
        p += n;
        len -= n;
    }
    return 0;
}

static int send_all(SOCKET s, const void *buf, int len) {
    const char *p = (const char *)buf;
    while (len > 0) {
        int n = send(s, p, len, 0);
        if (n <= 0) return -1;
        p += n;
        len -= n;
    }
    return 0;
}

static int mux_send(SOCKET s, uint32_t tag, const char *body) {
    char xml[2048];
    int n = snprintf(xml, sizeof xml, "%s%s%s", PLIST_HEAD, body, PLIST_TAIL);
    if (n <= 0 || n >= (int)sizeof xml) return -1;
    mux_header h = {(uint32_t)(sizeof h + n), 1, PLIST_MESSAGE, tag};
    if (send_all(s, &h, sizeof h) != 0) return -1;
    return send_all(s, xml, n);
}

/* Returns a malloc'd, NUL-terminated plist body, or NULL. */
static char *mux_recv(SOCKET s) {
    mux_header h;
    if (recv_all(s, &h, sizeof h) != 0) return NULL;
    if (h.length < sizeof h || h.length > 1024 * 1024) return NULL;
    uint32_t n = h.length - (uint32_t)sizeof h;
    char *body = (char *)malloc(n + 1);
    if (!body) return NULL;
    if (recv_all(s, body, (int)n) != 0) {
        free(body);
        return NULL;
    }
    body[n] = 0;
    return body;
}

/* Value of the first <key>name</key><integer>N</integer> at or after p. */
static int find_int(const char *p, const char *name, long *out, const char **after) {
    char key[64];
    snprintf(key, sizeof key, "<key>%s</key>", name);
    const char *k = strstr(p, key);
    if (!k) return -1;
    const char *v = strstr(k, "<integer>");
    if (!v) return -1;
    *out = strtol(v + 9, NULL, 10);
    if (after) *after = v + 9;
    return 0;
}

int usbmux_list_devices(int *ids, int max_ids) {
    SOCKET s = tcp_connect("127.0.0.1", USBMUX_PORT);
    if (s == INVALID_SOCKET) return -1;
    int count = -1;
    if (mux_send(s, 1, "<key>MessageType</key><string>ListDevices</string>") == 0) {
        char *body = mux_recv(s);
        if (body) {
            count = 0;
            const char *p = body;
            long id;
            /* USB devices first: two passes, USB-tagged entries then the rest. */
            for (int pass = 0; pass < 2; pass++) {
                p = body;
                while (count < max_ids && find_int(p, "DeviceID", &id, &p) == 0) {
                    /* A device entry: DeviceID ... Properties{ConnectionType ...}. */
                    const char *next = strstr(p, "<key>DeviceID</key>");
                    const char *usb = strstr(p, "<string>USB</string>");
                    int is_usb = usb && (!next || usb < next);
                    if ((pass == 0) != is_usb) continue;
                    int dup = 0;
                    for (int i = 0; i < count; i++) dup |= ids[i] == (int)id;
                    if (!dup) ids[count++] = (int)id;
                }
            }
            free(body);
        }
    }
    closesocket(s);
    return count;
}

SOCKET usbmux_connect(int device_id, int port) {
    SOCKET s = tcp_connect("127.0.0.1", USBMUX_PORT);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;
    char body[512];
    int port_be = ((port & 0xff) << 8) | ((port >> 8) & 0xff); /* network byte order */
    snprintf(body, sizeof body,
             "<key>MessageType</key><string>Connect</string>"
             "<key>DeviceID</key><integer>%d</integer>"
             "<key>PortNumber</key><integer>%d</integer>",
             device_id, port_be);
    long result = -1;
    if (mux_send(s, 2, body) == 0) {
        char *reply = mux_recv(s);
        if (reply) {
            find_int(reply, "Number", &result, NULL);
            free(reply);
        }
    }
    if (result != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
    return s;
}
