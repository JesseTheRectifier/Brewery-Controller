#include "modbus.h"

#include "bclock.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

uint16_t mb_crc16(const uint8_t *p, size_t n)
{
    uint16_t crc = 0xFFFF;
    while (n--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
    }
    return crc;
}

size_t mb_build(uint8_t *out, int unit, int fc, int address, int value)
{
    if (fc == MB_WRITE_COIL)
        value = value ? 0xFF00 : 0x0000;
    out[0] = (uint8_t)unit;
    out[1] = (uint8_t)fc;
    out[2] = (uint8_t)(address >> 8);
    out[3] = (uint8_t)address;
    out[4] = (uint8_t)(value >> 8);
    out[5] = (uint8_t)value;
    uint16_t crc = mb_crc16(out, 6);
    out[6] = (uint8_t)crc;            /* CRC is sent low byte first */
    out[7] = (uint8_t)(crc >> 8);
    return 8;
}

size_t mb_response_len(int fc, int quantity)
{
    switch (fc) {
    case MB_READ_COILS:
    case MB_READ_DI:      return 5 + (size_t)(quantity + 7) / 8;
    case MB_READ_HOLDING:
    case MB_READ_INPUT:   return 5 + (size_t)quantity * 2;
    case MB_WRITE_COIL:   return 8;
    default:              return 0;
    }
}

int mb_parse(const uint8_t *rsp, size_t len, int unit, int fc, int quantity,
             uint8_t *data, size_t *data_len)
{
    if (data_len)
        *data_len = 0;
    if (len < 5)
        return MB_EFRAME;
    uint16_t crc = mb_crc16(rsp, len - 2);
    if (rsp[len - 2] != (uint8_t)crc || rsp[len - 1] != (uint8_t)(crc >> 8))
        return MB_ECRC;
    if (rsp[0] != unit)
        return MB_EFRAME;
    if (rsp[1] == (uint8_t)(fc | 0x80))
        return len == 5 ? rsp[2] : MB_EFRAME;
    if (rsp[1] != fc || len != mb_response_len(fc, quantity))
        return MB_EFRAME;
    if (fc == MB_WRITE_COIL)
        return MB_OK;
    size_t n = rsp[2];
    if (n != len - 5)
        return MB_EFRAME;
    if (data)
        memcpy(data, rsp + 3, n);
    if (data_len)
        *data_len = n;
    return MB_OK;
}

int mb_bit(const uint8_t *data, int index)
{
    return (data[index / 8] >> (index % 8)) & 1;
}

uint16_t mb_reg(const uint8_t *data, int index)
{
    return (uint16_t)(data[2 * index] << 8 | data[2 * index + 1]);
}

float mb_float(const uint8_t *data, int reg_index, int hi_first)
{
    uint16_t a = mb_reg(data, reg_index), b = mb_reg(data, reg_index + 1);
    uint32_t bits = hi_first ? ((uint32_t)a << 16 | b) : ((uint32_t)b << 16 | a);
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

/* Read until `want` bytes, or a 5-byte exception, or the deadline. */
static int read_response(int fd, uint8_t *buf, size_t want, int fc, int timeout_ms, size_t *got)
{
    int64_t deadline = bclock_mono_ms() + timeout_ms;
    *got = 0;
    while (*got < want) {
        if (*got >= 2 && buf[1] == (uint8_t)(fc | 0x80) && *got >= 5)
            break;                                    /* exception response complete */
        int64_t left = deadline - bclock_mono_ms();
        if (left <= 0)
            return MB_ETIMEOUT;
        struct pollfd pf = { .fd = fd, .events = POLLIN };
        int r = poll(&pf, 1, (int)left);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return MB_EIO;
        }
        if (r == 0)
            return MB_ETIMEOUT;
        ssize_t n = read(fd, buf + *got, want - *got);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            return MB_EIO;
        }
        if (n == 0)
            return MB_EIO;                            /* TCP peer closed */
        *got += (size_t)n;
    }
    return MB_OK;
}

static void drain_input(int fd)
{
    uint8_t junk[64];
    struct pollfd pf = { .fd = fd, .events = POLLIN };
    while (poll(&pf, 1, 0) > 0 && (pf.revents & POLLIN) && read(fd, junk, sizeof junk) > 0)
        ;
}

int mb_transact(int fd, int unit, int fc, int address, int value, int timeout_ms,
                uint8_t *data, size_t *data_len)
{
    uint8_t req[8], rsp[MB_MAX_ADU];
    size_t len = mb_build(req, unit, fc, address, value);
    int quantity = fc == MB_WRITE_COIL ? 1 : value;
    size_t want = mb_response_len(fc, quantity);
    if (want == 0 || want > sizeof rsp)
        return MB_EFRAME;

    drain_input(fd);                                  /* late replies from a timed-out request */
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, req + off, len - off);
        if (w < 0) {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            return MB_EIO;
        }
        off += (size_t)w;
    }

    size_t got;
    int r = read_response(fd, rsp, want, fc, timeout_ms, &got);
    if (r != MB_OK)
        return r;
    return mb_parse(rsp, got, unit, fc, quantity, data, data_len);
}

static speed_t baud_const(int baud)
{
    switch (baud) {
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
    default: return 0;
    }
}

int mb_serial_open(const char *path, int baud)
{
    speed_t sp = baud_const(baud);
    if (!sp) {
        errno = EINVAL;
        return -1;
    }
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct termios t;
    if (tcgetattr(fd, &t) < 0) {
        close(fd);
        return -1;
    }
    /* raw 8N1, no flow control (cfmakeraw is not POSIX) */
    t.c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF);
    t.c_oflag &= ~(tcflag_t)OPOST;
    t.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t.c_cflag &= ~(tcflag_t)(CSIZE | PARENB | CSTOPB);
    t.c_cflag |= CS8 | CREAD | CLOCAL;
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    cfsetispeed(&t, sp);
    cfsetospeed(&t, sp);
    if (tcsetattr(fd, TCSANOW, &t) < 0) {
        close(fd);
        return -1;
    }
    tcflush(fd, TCIOFLUSH);
    return fd;
}

int mb_tcp_connect(const char *host, int port, int timeout_ms)
{
    char ports[8];
    snprintf(ports, sizeof ports, "%d", port);
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, ports, &hints, &res) != 0)
        return -1;

    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0)
            continue;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0)
            break;
        if (errno == EINPROGRESS) {
            struct pollfd pf = { .fd = fd, .events = POLLOUT };
            int soerr = 0;
            socklen_t sl = sizeof soerr;
            if (poll(&pf, 1, timeout_ms) == 1 &&
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0)
                break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}
