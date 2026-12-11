/* Minimal Modbus RTU master: framing + CRC (pure, unit-tested) and a blocking transaction over
 * any fd - a serial port (FreeWave) or a TCP socket to an RTU-over-TCP gateway (Coriolis).
 * Addresses are protocol (0-based) addresses, exactly as the legacy flows send them. */
#ifndef BREWERY_MODBUS_H
#define BREWERY_MODBUS_H

#include <stddef.h>
#include <stdint.h>

#define MB_MAX_ADU 256

enum mb_fc { MB_READ_COILS = 1, MB_READ_DI = 2, MB_READ_HOLDING = 3, MB_READ_INPUT = 4,
             MB_WRITE_COIL = 5 };

/* Result codes (> 0 = Modbus exception code from the device). */
#define MB_OK          0
#define MB_ETIMEOUT   -1
#define MB_ECRC       -2
#define MB_EFRAME     -3
#define MB_EIO        -4

uint16_t mb_crc16(const uint8_t *p, size_t n);

/* Build a request ADU into out (>= 8 bytes). For MB_WRITE_COIL `value` is 0/1; for reads it is
 * the quantity. Returns the ADU length. */
size_t mb_build(uint8_t *out, int unit, int fc, int address, int value);

/* Expected response length for a request (non-exception). */
size_t mb_response_len(int fc, int quantity);

/* Check a complete response. Reads: copies the data bytes (after the byte count) to data and
 * sets *data_len. Returns MB_OK, an exception code (> 0) or a negative error. */
int mb_parse(const uint8_t *rsp, size_t len, int unit, int fc, int quantity,
             uint8_t *data, size_t *data_len);

/* Data helpers. Bits: LSB of the first byte = first coil/input. */
int mb_bit(const uint8_t *data, int index);
uint16_t mb_reg(const uint8_t *data, int index);
/* Float from two registers: hi_first = first register holds the high word (FreeWave AI);
 * otherwise the first register holds the low word (Micro Motion, "word-swapped"). */
float mb_float(const uint8_t *data, int reg_index, int hi_first);

/* One request/response on fd, with a timeout for the whole response. Serial: call
 * mb_serial_open() first. Returns as mb_parse. */
int mb_transact(int fd, int unit, int fc, int address, int value, int timeout_ms,
                uint8_t *data, size_t *data_len);

/* Open a serial port 8N1, raw, at baud. -1 on error. */
int mb_serial_open(const char *path, int baud);
/* TCP connect with timeout. -1 on error. */
int mb_tcp_connect(const char *host, int port, int timeout_ms);

#endif
