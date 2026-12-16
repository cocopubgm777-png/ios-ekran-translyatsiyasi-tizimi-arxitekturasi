#ifndef USBMUX_H
#define USBMUX_H

#include <stdint.h>
#include <winsock2.h>
#include <ws2tcpip.h>

int net_init(void);
SOCKET tcp_connect(const char *host, int port);
int recv_all(SOCKET s, void *buf, int len);

/* Fills ids with attached devices (USB first). Returns count, or -1 when the
 * Apple Mobile Device Service is not reachable. */
int usbmux_list_devices(int *ids, int max_ids);

/* Opens a tunnel to `port` on the device; INVALID_SOCKET on failure. */
SOCKET usbmux_connect(int device_id, int port);

#endif
