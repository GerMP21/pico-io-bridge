// SPDX-License-Identifier: CC0-1.0
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

#include "tusb.h"
#include "device/dcd.h"
#include "usbip.h"

static void die(const char *what)
{
    perror(what);
    exit(1);
}

/********************************************************************************************
 * USB/IP, as documented in Documentation/usb/usbip_protocol.rst
 */
enum { CMD_SUBMIT = 1, CMD_UNLINK = 2, RET_SUBMIT = 3, RET_UNLINK = 4 };

struct packet {
    uint32_t command, seqnum, devid, direction, ep;
    uint32_t u[5];          // submit: flags, length, start frame, packets, interval
    uint8_t setup[8];
} TU_ATTR_PACKED;
TU_VERIFY_STATIC(sizeof(struct packet) == 48, "wrong size");

struct urb {
    struct urb *next;
    uint32_t seqnum, len, done;
    uint8_t setup[8];
    uint8_t data[];
};

struct endpoint {
    struct urb *urbs;       // what the host asked for
    uint8_t *buf;           // what the firmware asked for
    uint16_t len, done;
    bool busy, stalled;
};

static int host;            // socket
static bool gone;           // the computer has disconnected the board
static struct endpoint eps[16][2];
static bool setup_sent;     // the first request of endpoint 0 is being handled

static void transfer(bool out, void *buf, size_t len)
{
    for (uint8_t *p = buf; len && !gone;) {
        ssize_t n = out ? write(host, p, len) : read(host, p, len);
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            fprintf(stderr, "disconnected\n");
            gone = true;
            return;
        }
        p += n;
        len -= n;
    }
}

static void give_back(struct endpoint *ep, bool in, int32_t status)
{
    struct urb *urb = ep->urbs;
    struct packet ret = { htonl(RET_SUBMIT), htonl(urb->seqnum), .u = { htonl(status), htonl(urb->done) } };

    ep->urbs = urb->next;
    transfer(true, &ret, sizeof(ret));
    if (in)
        transfer(true, urb->data, urb->done);
    free(urb);
}

static void receive(void)
{
    struct packet p;
    transfer(false, &p, sizeof(p));
    if (gone)
        return;
    uint32_t seqnum = ntohl(p.seqnum);

    if (ntohl(p.command) == CMD_UNLINK) {
        uint32_t victim = ntohl(p.u[0]);
        struct packet ret = { htonl(RET_UNLINK), p.seqnum };
        for (int i = 0; i < 32; i++) {
            for (struct urb **u = &eps[i / 2][i % 2].urbs; *u; u = &(*u)->next) {
                if ((*u)->seqnum != victim)
                    continue;
                struct urb *gone = *u;
                *u = gone->next;
                free(gone);
                ret.u[0] = htonl(-ECONNRESET);
                if (i < 2)
                    setup_sent = false;
                break;
            }
        }
        transfer(true, &ret, sizeof(ret));
        return;
    }

    uint32_t len = ntohl(p.u[1]);
    bool in = ntohl(p.direction);
    uint32_t number = ntohl(p.ep) & 15;
    struct urb *urb = calloc(1, sizeof(*urb) + len);
    if (!urb)
        die("calloc");
    urb->seqnum = seqnum;
    urb->len = len;
    memcpy(urb->setup, p.setup, 8);
    if (!in)
        transfer(false, urb->data, len);
    // Every control request goes through one queue
    struct urb **last = &eps[number][number ? in : 0].urbs;
    while (*last)
        last = &(*last)->next;
    *last = urb;
}

/* Moves packets of 64 bytes, as the bus does. A transfer ends when it is full or with a short packet. */
static void move(uint8_t number, bool in)
{
    struct endpoint *ep = &eps[number][in];

    while (ep->urbs && ep->busy) {
        struct urb *urb = ep->urbs;
        uint32_t urb_left = urb->len - urb->done;
        uint32_t left = ep->len - ep->done;
        uint32_t packet = TU_MIN(64, in ? left : urb_left);

        if (packet > (in ? urb_left : left)) {
            fprintf(stderr, "babble on endpoint %u\n", number);
            packet = in ? urb_left : left;
        }
        if (in)
            memcpy(urb->data + urb->done, ep->buf + ep->done, packet);
        else
            memcpy(ep->buf + ep->done, urb->data + urb->done, packet);
        urb->done += packet;
        ep->done += packet;

        if (ep->done == ep->len || packet < 64) {
            ep->busy = false;
            dcd_event_xfer_complete(0, number | (in ? 0x80 : 0), ep->done, XFER_RESULT_SUCCESS, true);
        }
        if (urb->done == urb->len || (in && packet < 64))
            give_back(ep, in, 0);
    }
}

static void move_control(void)
{
    struct endpoint *queue = &eps[0][0];
    struct urb *urb = queue->urbs;

    if (!urb)
        return;
    if (!setup_sent) {
        setup_sent = true;
        eps[0][0].busy = eps[0][1].busy = false;
        dcd_event_setup_received(0, urb->setup, true);
        return;
    }
    bool request_in = urb->setup[0] & 0x80;
    for (int in = 0; in < 2; in++) {
        struct endpoint *ep = &eps[0][in];
        if (ep->stalled) {
            ep->stalled = false;
            eps[0][!in].stalled = false;
            setup_sent = false;
            urb->done = 0;
            give_back(queue, false, -EPIPE);
            return;
        }
        if (!ep->busy)
            continue;
        ep->busy = false;
        if (ep->len) {
            uint16_t len = TU_MIN(ep->len, urb->len - urb->done);
            if (in)
                memcpy(urb->data + urb->done, ep->buf, len);
            else
                memcpy(ep->buf, urb->data + urb->done, len);
            urb->done += len;
            dcd_event_xfer_complete(0, in ? 0x80 : 0, len, XFER_RESULT_SUCCESS, true);
        } else {
            dcd_event_xfer_complete(0, in ? 0x80 : 0, 0, XFER_RESULT_SUCCESS, true);
            // The status goes in the other direction
            if (in != request_in || !urb->len) {
                setup_sent = false;
                give_back(queue, request_in, 0);
                return;
            }
        }
    }
}

/* The controller, for TinyUSB */
void dcd_init(uint8_t rhport) { (void)rhport; }
void dcd_int_enable(uint8_t rhport) { (void)rhport; }
void dcd_int_disable(uint8_t rhport) { (void)rhport; }
void dcd_set_address(uint8_t rhport, uint8_t address) { (void)address; dcd_edpt_xfer(rhport, 0x80, NULL, 0); }
void dcd_remote_wakeup(uint8_t rhport) { (void)rhport; }
bool dcd_edpt_open(uint8_t rhport, tusb_desc_endpoint_t const *desc) { (void)rhport; (void)desc; return true; }
void dcd_edpt_close_all(uint8_t rhport) { (void)rhport; }
bool dcd_edpt_xfer(uint8_t rhport, uint8_t address, uint8_t *buffer, uint16_t len)
{
    (void)rhport;
    struct endpoint *ep = &eps[address & 15][address >> 7];
    ep->buf = buffer;
    ep->len = len;
    ep->done = 0;
    ep->busy = true;
    return true;
}
void dcd_edpt_stall(uint8_t rhport, uint8_t address) { (void)rhport; eps[address & 15][address >> 7].stalled = true; }
void dcd_edpt_clear_stall(uint8_t rhport, uint8_t address) { (void)rhport; eps[address & 15][address >> 7].stalled = false; }

void usbip_connect(void)
{
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets))
        die("socketpair");
    host = sockets[0];
    // The first time
    if (!tusb_inited()) {
        signal(SIGPIPE, SIG_IGN);
        tusb_init();
    }
    dcd_event_bus_reset(0, TUSB_SPEED_FULL, true);

    const char *path = "/sys/devices/platform/vhci_hcd.0/attach";
    int attach = open(path, O_WRONLY);
    if (attach < 0)
        die(path);
    // Port, socket, device and speed, which is USB_SPEED_FULL. The port can still be busy with the last connection.
    for (int i = 0; dprintf(attach, "0 %d 1 2", sockets[1]) < 0; i++) {
        if (i == 50)
            die("attach");
        usleep(100000);
    }
    close(attach);
    close(sockets[1]);
}

// The board keeps its power, and everything that it was doing
static void connect_again(void)
{
    close(host);
    for (int i = 0; i < 32; i++) {
        for (struct urb *urb = eps[i / 2][i % 2].urbs, *next; urb; urb = next) {
            next = urb->next;
            free(urb);
        }
    }
    memset(eps, 0, sizeof(eps));
    setup_sent = gone = false;
    sleep(1);
    usbip_connect();
}

void usbip_wait(void)
{
    if (gone)
        connect_again();
    struct pollfd wait = { .fd = host, .events = POLLIN };
    if (poll(&wait, 1, 1) > 0)
        receive();
}

void usbip_move(void)
{
    move_control();
    for (int ep = 1; ep < 16; ep++) {
        move(ep, false);
        move(ep, true);
    }
}
