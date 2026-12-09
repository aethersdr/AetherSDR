# CTR2 USB link: firmware reference implementation

`ctr2_link.h` and `ctr2_link.c` implement both ends of the CTR2 USB link
(wire format version 0) in portable C99. They have no heap use and no
dependencies beyond `<stdint.h>` and `<stddef.h>`, plus `<math.h>` for the
optional spectrum band-edge helper.

These two files are **MIT-licensed**, unlike the rest of AetherSDR (GPLv3), so
they can be copied into the controller firmware as-is or used as a guide.

The specification, message flow and hex test vectors are in
[`docs/ctr2-usb-relay-design.md`](../../docs/ctr2-usb-relay-design.md).
AetherSDR's test suite compiles these files and checks them against the
application's own codec (`tests/ctr2_hid_reference_test.cpp`), so they stay
correct as the host side changes.

## Minimal use

AetherSDR starts the link: when the operator presses Start it sends HELLO,
repeated about once a second until the CTR2 answers READY. AetherSDR then
opens the radio connection and sends READY (connected) or CLOSED (failed).

```c
static ctr2_tx tx;
static ctr2_rx rx;
static int waiting_for_host = 1;  /* from power-up, and after answering, until the host's READY/CLOSED */

void link_init(void)                        /* once, at power-up */
{
    ctr2_rx_init(&rx);                      /* plain version 0, no extensions */
    ctr2_tx_reset(&tx);
}

static void send_report(void *ctx, const uint8_t r[CTR2_REPORT_BYTES])
{
    uint8_t buf[1 + CTR2_REPORT_BYTES] = {CTR2_REPORT_ID};
    memcpy(buf + 1, r, CTR2_REPORT_BYTES);
    usb_hid_send(buf, sizeof buf);          /* your USB stack */
}

static void answer_hello(void)              /* also: send HELLO to force a restart */
{
    ctr2_rx_reset(&rx);
    ctr2_tx_reset(&tx);
    waiting_for_host = 1;
    ctr2_tx_send(&tx, CTR2_TYPE_READY, NULL, 0, send_report, NULL);
}

void on_hid_report(const uint8_t r[CTR2_REPORT_BYTES])  /* after report ID */
{
    uint8_t type;
    const uint8_t *data;
    uint16_t len;
    if (r[0] == CTR2_MARKER && r[3] == CTR2_TYPE_HELLO) {
        answer_hello();                     /* the host is calling (again) */
        return;
    }
    if (waiting_for_host) {
        /* Skip anything left over from before; data reports never start
         * with 0xFF, so only a real READY/CLOSED header ends this. */
        if (r[0] != CTR2_MARKER || (r[3] != CTR2_TYPE_READY && r[3] != CTR2_TYPE_CLOSED)) {
            return;
        }
        waiting_for_host = 0;
        ctr2_rx_reset(&rx);
    }
    switch (ctr2_rx_feed(&rx, r, &type, &data, &len)) {
    case CTR2_RX_MESSAGE:
        if (type == CTR2_TYPE_READY)  radio_connected();       /* = Wi-Fi TCP connect */
        if (type == CTR2_TYPE_CLOSED) radio_disconnected();    /* = Wi-Fi TCP close; host calls again */
        if (type == CTR2_TYPE_DATA)   radio_bytes(data, len);  /* same parser as TCP  */
        if (type == CTR2_TYPE_DATAGRAM)                        /* one UDP datagram    */
            radio_udp((uint16_t)((data[0] << 8) | data[1]), data + 2, (uint16_t)(len - 2));
        break;
    case CTR2_RX_ERROR:
        radio_disconnected();
        ctr2_rx_reset(&rx);
        ctr2_tx_reset(&tx);
        waiting_for_host = 1;
        ctr2_tx_send(&tx, CTR2_TYPE_HELLO, NULL, 0, send_report, NULL);  /* restart */
        break;
    case CTR2_RX_PENDING:
        break;
    }
}

void send_to_radio(const uint8_t *cmd, uint16_t len)  /* only after READY; <= 512 */
{
    ctr2_tx_send(&tx, CTR2_TYPE_DATA, cmd, len, send_report, NULL);
}

void send_udp_to_radio(uint16_t port, const uint8_t *d, uint16_t len)  /* <= 1472 */
{
    /* e.g. the UDP registration datagram to port 4992 */
    ctr2_tx_send_datagram(&tx, port, d, len, send_report, NULL);
}
```

## TCI mode

A device can carry TCI to AetherSDR's TCI server instead of the radio's Flex
API stream (capability bit 6, `CTR2_CAP_TCI`; see `ctr2_link.h`). Offer the
bit in Feature report `0x02`, and use TCI only if the host's Set accepts it.
Then, in TCI mode:

```c
static int tci_mode;                        /* the operator's choice, e.g. a menu item */
static uint32_t accepted;                   /* the host's Set, masked by your offer */

static void answer_hello(void)
{
    ctr2_rx_reset(&rx);
    ctr2_tx_reset(&tx);
    waiting_for_host = 1;
    const uint8_t answer = (tci_mode && (accepted & CTR2_CAP_TCI)) ? CTR2_EXT_TCI_READY
                                                                   : CTR2_TYPE_READY;
    ctr2_tx_send(&tx, answer, NULL, 0, send_report, NULL);
}

/* After the host's READY, DATA is TCI text: feed it to a parser that splits
 * on ';', and send commands as DATA. Send at least one DATA every
 * CTR2_TCI_KEEPALIVE_MS; ";" alone is enough. */
void send_tci(const char *cmd, uint16_t len)       /* e.g. "vfo:0,0,14074000;" */
{
    ctr2_tx_send(&tx, CTR2_TYPE_DATA, (const uint8_t *)cmd, len, send_report, NULL);
}
```

To switch between Flex and TCI, or to restart for any reason, send HELLO. A
host that accepted the bit answers with its own HELLO, and `answer_hello()`
picks READY or TCI_READY for the mode the device is in now.
