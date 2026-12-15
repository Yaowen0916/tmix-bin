/* MPU-PC98 UART surface + WinMM host bridge. See mpu_pc98.h. */
#include "mpu_pc98.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

void rt_log(const char *format, ...);

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#else
#include <pthread.h>
#endif

#define RX_CAPACITY 4096
#define SYSEX_IN_BUFFERS 4
#define SYSEX_IN_SIZE 2048
#define SYSEX_OUT_MAX 65536

static uint16_t mpu_base = 0xE0D0;
static int mpu_ready;
static int uart_mode;
static uint8_t rx_ring[RX_CAPACITY];
static unsigned rx_head; /* consumer (guest thread) */
static unsigned rx_tail; /* producer (WinMM callback / ACK) */
static unsigned long rx_bytes, tx_bytes, rx_dropped;

#ifdef _WIN32
static CRITICAL_SECTION rx_lock;
static HMIDIIN midi_in;
static HMIDIOUT midi_out;
static char midi_out_want[128]; /* opened lazily on first guest TX byte:
                                  FM games never write, so they never claim
                                  the (possibly single-client) USB device */
static int midi_out_tried;
static MIDIHDR sysex_in_hdr[SYSEX_IN_BUFFERS];
static char sysex_in_data[SYSEX_IN_BUFFERS][SYSEX_IN_SIZE];
static volatile int sysex_in_done[SYSEX_IN_BUFFERS];
static int sysex_in_armed[SYSEX_IN_BUFFERS];
#else
static pthread_mutex_t rx_lock = PTHREAD_MUTEX_INITIALIZER;
#endif

static void lock_rx(void)
{
#ifdef _WIN32
    EnterCriticalSection(&rx_lock);
#else
    pthread_mutex_lock(&rx_lock);
#endif
}
static void unlock_rx(void)
{
#ifdef _WIN32
    LeaveCriticalSection(&rx_lock);
#else
    pthread_mutex_unlock(&rx_lock);
#endif
}

static void rx_push_locked(uint8_t byte)
{
    unsigned next = (rx_tail + 1) % RX_CAPACITY;
    if (next == rx_head) {
        rx_dropped++;
        return;
    }
    rx_ring[rx_tail] = byte;
    rx_tail = next;
    rx_bytes++;
}

void mpu_pc98_inject_rx(const uint8_t *bytes, size_t count)
{
    if (!mpu_ready) return;
    lock_rx();
    for (size_t i = 0; i < count; i++) rx_push_locked(bytes[i]);
    unlock_rx();
}

static void rx_push_ack(void)
{
    uint8_t ack = 0xFE;
    mpu_pc98_inject_rx(&ack, 1);
}

int mpu_pc98_rx_pending(void)
{
    return rx_head != rx_tail;
}

int mpu_pc98_uart_mode(void)
{
    return uart_mode;
}

unsigned long mpu_pc98_tx_byte_count(void) { return tx_bytes; }
unsigned long mpu_pc98_rx_byte_count(void) { return rx_bytes; }

int mpu_pc98_is_port(uint16_t port)
{
    return port == mpu_base || port == (uint16_t)(mpu_base + 2);
}

/* ---- guest TX: assemble the byte stream into WinMM messages ---- */
static uint8_t tx_status;      /* running status, 0 = none */
static uint8_t tx_data[2];
static int tx_have, tx_need;
static uint8_t *tx_sysex;
static size_t tx_sysex_len, tx_sysex_cap;
static int tx_in_sysex;

#ifdef _WIN32
static int find_midi_out(const char *want);
static void ensure_midi_out(void)
{
    if (midi_out || midi_out_tried || !midi_out_want[0]) return;
    midi_out_tried = 1;
    int id = find_midi_out(midi_out_want);
    if (id < 0) {
        rt_log("mpu-pc98: MIDI Out \"%s\" not found, Out silent", midi_out_want);
    } else if (midiOutOpen(&midi_out, (UINT)id, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        rt_log("mpu-pc98: midiOutOpen failed for \"%s\", Out silent", midi_out_want);
        midi_out = 0;
    } else {
        rt_log("mpu-pc98: MIDI Out open (first guest TX): %s", midi_out_want);
    }
}
/* SysEx-out headers still owned by the driver; freed when it lets go. */
static MIDIHDR *sysex_out_pending[8];

static void sysex_out_reap(void)
{
    for (int i = 0; i < 8; i++) {
        MIDIHDR *hdr = sysex_out_pending[i];
        if (!hdr) continue;
        if (midiOutUnprepareHeader(midi_out, hdr, sizeof(*hdr)) == MMSYSERR_NOERROR) {
            free(hdr->lpData);
            free(hdr);
            sysex_out_pending[i] = 0;
        }
    }
}

static void host_send_short(const uint8_t *bytes, int count)
{
    ensure_midi_out();
    if (!midi_out) return;
    DWORD msg = bytes[0];
    if (count > 1) msg |= (DWORD)bytes[1] << 8;
    if (count > 2) msg |= (DWORD)bytes[2] << 16;
    midiOutShortMsg(midi_out, msg);
}

static void host_send_sysex(const uint8_t *bytes, size_t count)
{
    ensure_midi_out();
    if (!midi_out) return;
    sysex_out_reap();
    MIDIHDR *hdr = (MIDIHDR *)calloc(1, sizeof(*hdr));
    char *data = (char *)malloc(count);
    if (!hdr || !data) {
        free(hdr);
        free(data);
        return;
    }
    memcpy(data, bytes, count);
    hdr->lpData = data;
    hdr->dwBufferLength = (DWORD)count;
    if (midiOutPrepareHeader(midi_out, hdr, sizeof(*hdr)) != MMSYSERR_NOERROR ||
        midiOutLongMsg(midi_out, hdr, sizeof(*hdr)) != MMSYSERR_NOERROR) {
        midiOutUnprepareHeader(midi_out, hdr, sizeof(*hdr));
        free(data);
        free(hdr);
        return;
    }
    for (int i = 0; i < 8; i++) {
        if (!sysex_out_pending[i]) {
            sysex_out_pending[i] = hdr;
            return;
        }
    }
    /* Pool full: leave it queued; shutdown reaps what it can. */
}
#else
static void host_send_short(const uint8_t *bytes, int count)
{
    (void)bytes;
    (void)count;
}
static void host_send_sysex(const uint8_t *bytes, size_t count)
{
    (void)bytes;
    (void)count;
}
#endif

static int channel_data_count(uint8_t status)
{
    uint8_t kind = status & 0xF0;
    return (kind == 0xC0 || kind == 0xD0) ? 1 : 2;
}

static void tx_feed(uint8_t byte)
{
    tx_bytes++;
    if (byte >= 0xF8) { /* real-time: pass through, disturb nothing */
        host_send_short(&byte, 1);
        return;
    }
    if (tx_in_sysex) {
        if (tx_sysex_len < SYSEX_OUT_MAX) {
            if (tx_sysex_len == tx_sysex_cap) {
                size_t cap = tx_sysex_cap ? tx_sysex_cap * 2 : 256;
                uint8_t *grown = (uint8_t *)realloc(tx_sysex, cap);
                if (!grown) {
                    tx_in_sysex = 0;
                    return;
                }
                tx_sysex = grown;
                tx_sysex_cap = cap;
            }
            tx_sysex[tx_sysex_len++] = byte;
        }
        if (byte == 0xF7) {
            host_send_sysex(tx_sysex, tx_sysex_len);
            tx_in_sysex = 0;
            tx_sysex_len = 0;
        } else if (byte >= 0x80 && tx_sysex_len > 1) { /* aborted by a new status byte (len 1 = the opening F0 itself) */
            tx_in_sysex = 0;
            tx_sysex_len = 0;
            tx_feed(byte);
            tx_bytes--; /* counted once, at the outer call */
        }
        return;
    }
    if (byte == 0xF0) {
        tx_in_sysex = 1;
        tx_sysex_len = 0;
        tx_status = 0;
        tx_have = tx_need = 0;
        tx_feed(byte); /* now in sysex: appends the F0 */
        tx_bytes--;
        return;
    }
    if (byte >= 0x80) {
        tx_have = 0;
        if (byte < 0xF0) {
            tx_status = byte;
            tx_need = channel_data_count(byte);
        } else if (byte == 0xF1 || byte == 0xF3) {
            tx_status = byte;
            tx_need = 1;
        } else if (byte == 0xF2) {
            tx_status = byte;
            tx_need = 2;
        } else { /* F6 tune request, F7 stray EOX: single byte */
            tx_status = 0;
            tx_need = 0;
            if (byte == 0xF6) host_send_short(&byte, 1);
        }
        return;
    }
    if (!tx_status || tx_need == 0) return; /* data with no status: drop */
    tx_data[tx_have++] = byte;
    if (tx_have >= tx_need) {
        uint8_t msg[3] = {tx_status, tx_data[0], tx_data[1]};
        host_send_short(msg, 1 + tx_need);
        tx_have = 0;
        if (tx_status >= 0xF0) tx_status = 0; /* system common: no running */
    }
}

/* ---- guest ports ---- */
uint8_t mpu_pc98_read(uint16_t port)
{
    if (port == (uint16_t)(mpu_base + 2)) {
        /* bit7: 0 = RX pending; bit6: 0 = ready to accept a byte. */
        return mpu_pc98_rx_pending() ? 0x00 : 0x80;
    }
    lock_rx();
    uint8_t value = 0xFF; /* empty read: nothing modelled, return FFh */
    if (rx_head != rx_tail) {
        value = rx_ring[rx_head];
        rx_head = (rx_head + 1) % RX_CAPACITY;
    }
    unlock_rx();
    return value;
}

void mpu_pc98_write(uint16_t port, uint8_t value)
{
    if (port == mpu_base) {
        tx_feed(value);
        return;
    }
    /* command port */
    if (value == 0xFF) { /* reset */
        lock_rx();
        rx_head = rx_tail = 0;
        unlock_rx();
        uart_mode = 0;
        tx_status = 0;
        tx_have = tx_need = 0;
        tx_in_sysex = 0;
        tx_sysex_len = 0;
        rx_push_ack();
        rt_log("mpu-pc98: reset (ACK queued), base %04xh", mpu_base);
    } else if (value == 0x3F) { /* UART mode */
        uart_mode = 1;
        rx_push_ack();
        rt_log("mpu-pc98: UART mode (ACK queued)");
    } else {
        static unsigned unknown_logged;
        if (unknown_logged++ < 8)
            rt_log("mpu-pc98: command %02xh not modelled (UART surface only)", value);
    }
}

int mpu_pc98_poll(void)
{
#ifdef _WIN32
    if (midi_in) {
        for (int i = 0; i < SYSEX_IN_BUFFERS; i++) {
            if (sysex_in_done[i]) {
                sysex_in_done[i] = 0;
                sysex_in_hdr[i].dwBytesRecorded = 0;
                if (midiInAddBuffer(midi_in, &sysex_in_hdr[i],
                                    sizeof(sysex_in_hdr[i])) != MMSYSERR_NOERROR)
                    sysex_in_armed[i] = 0;
            }
        }
    }
    if (midi_out) sysex_out_reap();
#endif
    return uart_mode && mpu_pc98_rx_pending();
}

/* ---- host device selection ---- */
#ifdef _WIN32
static int name_is_none(const char *name)
{
    if (!name || !*name) return 1;
    const char *none = "none";
    for (int i = 0; i < 4; i++)
        if (tolower((unsigned char)name[i]) != none[i]) return 0;
    return name[4] == 0;
}

static int contains_ci(const char *haystack, const char *needle)
{
    size_t n = strlen(needle);
    if (!n) return 0;
    for (const char *p = haystack; *p; p++) {
        size_t i = 0;
        while (i < n && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == n) return 1;
    }
    return 0;
}

static void CALLBACK midi_in_callback(HMIDIIN handle, UINT msg, DWORD_PTR instance,
                                      DWORD_PTR param1, DWORD_PTR param2)
{
    (void)handle;
    (void)instance;
    if (msg == MIM_DATA) {
        uint8_t bytes[3] = {(uint8_t)param1, (uint8_t)(param1 >> 8),
                            (uint8_t)(param1 >> 16)};
        int count = 1;
        if (bytes[0] < 0xF0) count = 1 + channel_data_count(bytes[0]);
        else if (bytes[0] == 0xF1 || bytes[0] == 0xF3) count = 2;
        else if (bytes[0] == 0xF2) count = 3;
        mpu_pc98_inject_rx(bytes, (size_t)count);
    } else if (msg == MIM_LONGDATA) {
        MIDIHDR *hdr = (MIDIHDR *)param1;
        (void)param2;
        if (hdr->dwBytesRecorded)
            mpu_pc98_inject_rx((const uint8_t *)hdr->lpData, hdr->dwBytesRecorded);
        for (int i = 0; i < SYSEX_IN_BUFFERS; i++)
            if (hdr == &sysex_in_hdr[i]) sysex_in_done[i] = 1;
    }
}

static int find_midi_in(const char *want)
{
    UINT count = midiInGetNumDevs();
    int substring = -1;
    for (UINT i = 0; i < count; i++) {
        MIDIINCAPSA caps;
        if (midiInGetDevCapsA(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
        rt_log("mpu-pc98: MIDI In device %u: %s", i, caps.szPname);
        if (contains_ci(caps.szPname, want) && contains_ci(want, caps.szPname))
            return (int)i; /* exact (case-insensitive) */
        if (substring < 0 && contains_ci(caps.szPname, want)) substring = (int)i;
    }
    return substring;
}

static int find_midi_out(const char *want)
{
    UINT count = midiOutGetNumDevs();
    int substring = -1;
    for (UINT i = 0; i < count; i++) {
        MIDIOUTCAPSA caps;
        if (midiOutGetDevCapsA(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
        rt_log("mpu-pc98: MIDI Out device %u: %s", i, caps.szPname);
        if (contains_ci(caps.szPname, want) && contains_ci(want, caps.szPname))
            return (int)i;
        if (substring < 0 && contains_ci(caps.szPname, want)) substring = (int)i;
    }
    return substring;
}

static void mpu_shutdown(void)
{
    if (midi_in) {
        midiInStop(midi_in);
        midiInReset(midi_in);
        for (int i = 0; i < SYSEX_IN_BUFFERS; i++)
            if (sysex_in_armed[i])
                midiInUnprepareHeader(midi_in, &sysex_in_hdr[i],
                                      sizeof(sysex_in_hdr[i]));
        midiInClose(midi_in);
        midi_in = 0;
    }
    if (midi_out) {
        midiOutReset(midi_out);
        sysex_out_reap();
        midiOutClose(midi_out);
        midi_out = 0;
    }
    if (rx_dropped) rt_log("mpu-pc98: %lu RX bytes dropped (ring full)", rx_dropped);
    rt_log("mpu-pc98: shutdown, guest TX %lu bytes, RX queued %lu bytes",
           tx_bytes, rx_bytes);
}
#endif /* _WIN32 */

void mpu_pc98_init(void)
{
    if (mpu_ready) return;
#ifdef _WIN32
    InitializeCriticalSection(&rx_lock);
#endif
    mpu_ready = 1;

    const char *base_env = getenv("RETROPC98_MIDI_BASE");
    if (base_env && *base_env) {
        long base = strtol(base_env, 0, 16);
        if (base >= 0xC0D0 && base <= 0xF8D0 && ((base - 0xC0D0) % 0x800) == 0)
            mpu_base = (uint16_t)base;
        else
            rt_log("mpu-pc98: RETROPC98_MIDI_BASE=%s ignored (want C0D0..F8D0 step 800, hex)",
                   base_env);
    }

    const char *in_name = getenv("RETROPC98_MIDI_IN_DEVICE");
    const char *out_name = getenv("RETROPC98_MIDI_OUT_DEVICE");
    if (!out_name) out_name = "USB MIDI"; /* launcher default; silent if absent */
    rt_log("mpu-pc98: base %04xh/%04xh, MIDI In \"%s\", MIDI Out \"%s\" "
           "(current FM games do not read this board)",
           mpu_base, (unsigned)(mpu_base + 2),
           in_name ? in_name : "None", out_name);

#ifdef _WIN32
    atexit(mpu_shutdown);
    if (!name_is_none(in_name)) {
        int id = find_midi_in(in_name);
        if (id < 0) {
            rt_log("mpu-pc98: MIDI In \"%s\" not found, In disabled", in_name);
        } else if (midiInOpen(&midi_in, (UINT)id, (DWORD_PTR)midi_in_callback, 0,
                              CALLBACK_FUNCTION) != MMSYSERR_NOERROR) {
            rt_log("mpu-pc98: midiInOpen failed for \"%s\", In disabled", in_name);
            midi_in = 0;
        } else {
            for (int i = 0; i < SYSEX_IN_BUFFERS; i++) {
                memset(&sysex_in_hdr[i], 0, sizeof(sysex_in_hdr[i]));
                sysex_in_hdr[i].lpData = sysex_in_data[i];
                sysex_in_hdr[i].dwBufferLength = SYSEX_IN_SIZE;
                if (midiInPrepareHeader(midi_in, &sysex_in_hdr[i],
                                        sizeof(sysex_in_hdr[i])) == MMSYSERR_NOERROR &&
                    midiInAddBuffer(midi_in, &sysex_in_hdr[i],
                                    sizeof(sysex_in_hdr[i])) == MMSYSERR_NOERROR)
                    sysex_in_armed[i] = 1;
            }
            midiInStart(midi_in);
            rt_log("mpu-pc98: MIDI In open: %s", in_name);
        }
    }
    if (!name_is_none(out_name)) {
        strncpy(midi_out_want, out_name, sizeof(midi_out_want) - 1);
        rt_log("mpu-pc98: MIDI Out \"%s\" will open on first guest TX byte", out_name);
    }
#else
    (void)in_name;
    (void)out_name;
#endif
}
