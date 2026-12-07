// $Id$
/*
 * Linux emulation: MIDI via the ALSA sequencer
 *
 * One ALSA client with 8 duplex ports and 4 output ports:
 *   "USB1".."USB4"   -> MIOS32 ports USB0..USB3 (package based driver)
 *   "IN1/OUT1".."IN4/OUT4" -> MIOS32 ports UART0..UART3 (byte based driver)
 *   "IIC1".."IIC4"   -> MIOS32 ports IIC0..IIC3 (package based, OUT only
 *                       like MBHP_IIC_MIDI with the firmware's configuration)
 *
 * USB1 is also the debug port of the firmware (MIOS32_MIDI_DEBUG_PORT), just
 * like on the hardware: MIOS Studio connected to USB1 gets the terminal.
 * In addition, debug messages are printed to stdout, and EMU_MIDI_TerminalInput()
 * sends a line to the terminal (as MIOS Studio would do it).
 *
 * Without ALSA (no /dev/snd/seq) the emulation continues without MIDI; the
 * debug output and terminal input still work.
 *
 * Threading: the ALSA handle is only accessed with alsa_mutex taken; one
 * receive thread converts incoming events to bytes/packages and stores them
 * in the receive buffers, which the firmware polls.
 */

#include <alsa/asoundlib.h>
#include <stdatomic.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <mios32.h>
#include <seq_bpm.h>

#include "emu.h"

#define NUM_USB  4
#define NUM_UART MIOS32_UART_NUM
#define NUM_IIC  MIOS32_IIC_MIDI_NUM
#define NUM_PORTS (NUM_USB + NUM_UART + NUM_IIC)
#define FIRST_IIC (NUM_USB + NUM_UART)

#define UART_RX_BUFFER_SIZE 4096
#define USB_RX_BUFFER_SIZE  1024   // packages
#define SYSEX_ENCODER_SIZE  65536  // max. SysEx length sent in one ALSA event

static snd_seq_t *seq;
static int seq_client;
static int seq_port[NUM_PORTS];          // ALSA port of USB0..3, UART0..3, IIC0..3
static snd_midi_event_t *encoder[NUM_PORTS];
static snd_midi_event_t *decoder;
static pthread_mutex_t alsa_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t rx_thread;
static int rx_thread_running;
static int stop_pipe[2] = { -1, -1 };

static int debug_output_enabled = 1;

// sent MIDI events (all ports), for the selftest
static atomic_uint tx_note_on_ctr, tx_clock_ctr;
static atomic_uint tx_port_note_on_ctr[NUM_PORTS]; // per port (index as seq_port[])

// longest time between two sent MIDI clocks (any port), for the stress test
static pthread_mutex_t clock_gap_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct timespec last_clock_time;
static long clock_gap_max_us;

static void clock_gap_update(void)
{
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  pthread_mutex_lock(&clock_gap_mutex);
  if( last_clock_time.tv_sec || last_clock_time.tv_nsec ) {
    long us = (now.tv_sec - last_clock_time.tv_sec) * 1000000L + (now.tv_nsec - last_clock_time.tv_nsec) / 1000;
    if( us > clock_gap_max_us )
      clock_gap_max_us = us;
  }
  last_clock_time = now;
  pthread_mutex_unlock(&clock_gap_mutex);
}

// returns the longest gap in uS since the last reset, and optionally resets
// the measurement (the next clock starts it again)
long EMU_MIDI_ClockGapMaxGet(int reset)
{
  pthread_mutex_lock(&clock_gap_mutex);
  long us = clock_gap_max_us;
  if( reset ) {
    clock_gap_max_us = 0;
    last_clock_time.tv_sec = last_clock_time.tv_nsec = 0;
  }
  pthread_mutex_unlock(&clock_gap_mutex);
  return us;
}

// note capture of one port for tests (EMU_MIDI_TxCaptureStart())
#define TX_CAPTURE_SIZE 512
static pthread_mutex_t capture_mutex = PTHREAD_MUTEX_INITIALIZER;
static int capture_port_ix = -1;
static int capture_num;
static int capture_cc;
static emu_midi_note_t capture_buf[TX_CAPTURE_SIZE];

static void tx_capture(int port_ix, const u8 *msg)
{
  pthread_mutex_lock(&capture_mutex);
  if( port_ix >= 0 && port_ix == capture_port_ix && capture_num < TX_CAPTURE_SIZE ) {
    emu_midi_note_t *n = &capture_buf[capture_num++];
    n->tick = SEQ_BPM_TickGet();
    n->chn = msg[0] & 0x0f;
    n->note = msg[1];
    n->is_cc = (msg[0] & 0xf0) == 0xb0;
    n->velocity = (((msg[0] & 0xf0) == 0x90) || n->is_cc) ? msg[2] : 0;
  }
  pthread_mutex_unlock(&capture_mutex);
}

static void tx_stats(int port_ix, const u8 *buffer, int len)
{
  // running status may be used on UARTs - only status bytes are counted
  for(int i=0; i<len; ++i) {
    if( buffer[i] == 0xf8 ) {
      ++tx_clock_ctr;
      clock_gap_update();
    }
    else if( (buffer[i] & 0xe0) == 0x80 && i+2 < len ) { // note on or off
      if( (buffer[i] & 0xf0) == 0x90 && buffer[i+2] ) {
        ++tx_note_on_ctr;
        if( port_ix >= 0 && port_ix < NUM_PORTS )
          ++tx_port_note_on_ctr[port_ix];
      }
      tx_capture(port_ix, &buffer[i]);
    }
    else if( (buffer[i] & 0xf0) == 0xb0 && i+2 < len && capture_cc ) {
      tx_capture(port_ix, &buffer[i]);
    }
  }
}

void EMU_MIDI_TxStatsGet(u32 *note_on, u32 *clock)
{
  *note_on = tx_note_on_ctr;
  *clock = tx_clock_ctr;
}

// index of a MIOS32 port in seq_port[] (USB0..3, UART0..3, IIC0..3; DEFAULT
// is resolved to the default port), -1 for other ports
static int tx_port_ix(mios32_midi_port_t port)
{
  if( port == DEFAULT )
    port = MIOS32_MIDI_DefaultPortGet();
  if( port >= USB0 && port < USB0 + NUM_USB )
    return port - USB0;
  if( port >= UART0 && port < UART0 + NUM_UART )
    return NUM_USB + (port - UART0);
  if( port >= IIC0 && port < IIC0 + NUM_IIC )
    return FIRST_IIC + (port - IIC0);
  return -1;
}

// starts capturing note on/off events sent to a port (discards earlier ones)
void EMU_MIDI_TxCaptureStart(mios32_midi_port_t port)
{
  pthread_mutex_lock(&capture_mutex);
  capture_port_ix = tx_port_ix(port);
  capture_num = 0;
  capture_cc = 0;
  pthread_mutex_unlock(&capture_mutex);
}

// the same, CCs are captured as well (is_cc = 1)
void EMU_MIDI_TxCaptureStartCC(mios32_midi_port_t port)
{
  EMU_MIDI_TxCaptureStart(port);
  pthread_mutex_lock(&capture_mutex);
  capture_cc = 1;
  pthread_mutex_unlock(&capture_mutex);
}

// copies up to max captured events, returns their number
int EMU_MIDI_TxCaptureGet(emu_midi_note_t *notes, int max)
{
  pthread_mutex_lock(&capture_mutex);
  int n = capture_num < max ? capture_num : max;
  memcpy(notes, capture_buf, n * sizeof(emu_midi_note_t));
  pthread_mutex_unlock(&capture_mutex);
  return n;
}

// note-ons sent to a MIOS32 port (USB0..3, UART0..3, IIC0..3; DEFAULT is
// resolved to the default port); 0 for other ports
u32 EMU_MIDI_TxNoteOnsGet(mios32_midi_port_t port)
{
  int ix = tx_port_ix(port);
  return ix < 0 ? 0 : tx_port_note_on_ctr[ix];
}


/////////////////////////////////////////////////////////////////////////////
// receive buffers
/////////////////////////////////////////////////////////////////////////////
static pthread_mutex_t rx_mutex = PTHREAD_MUTEX_INITIALIZER;

static u8 uart_rx_buffer[NUM_UART][UART_RX_BUFFER_SIZE];
static u16 uart_rx_head[NUM_UART], uart_rx_tail[NUM_UART], uart_rx_size[NUM_UART];

static mios32_midi_package_t usb_rx_buffer[USB_RX_BUFFER_SIZE];
static u16 usb_rx_head, usb_rx_tail, usb_rx_size;

static void uart_rx_put(int uart, u8 b)
{
  pthread_mutex_lock(&rx_mutex);
  if( uart_rx_size[uart] < UART_RX_BUFFER_SIZE ) {
    uart_rx_buffer[uart][uart_rx_head[uart]] = b;
    uart_rx_head[uart] = (uart_rx_head[uart] + 1) % UART_RX_BUFFER_SIZE;
    ++uart_rx_size[uart];
  } // else: overrun, byte dropped (like a real UART)
  pthread_mutex_unlock(&rx_mutex);
}

static void usb_rx_put(mios32_midi_package_t p)
{
  pthread_mutex_lock(&rx_mutex);
  if( usb_rx_size < USB_RX_BUFFER_SIZE ) {
    usb_rx_buffer[usb_rx_head] = p;
    usb_rx_head = (usb_rx_head + 1) % USB_RX_BUFFER_SIZE;
    ++usb_rx_size;
  }
  pthread_mutex_unlock(&rx_mutex);
}


/////////////////////////////////////////////////////////////////////////////
// MIDI byte stream -> USB MIDI packages (one parser per USB cable)
/////////////////////////////////////////////////////////////////////////////
typedef struct {
  u8 status;       // running status (0: none)
  u8 data[2];
  u8 num_data;
  u8 in_sysex;
  u8 sysex[3];
  u8 num_sysex;
} usb_parser_t;

static usb_parser_t usb_parser[NUM_USB];

// the parsers are fed by the ALSA thread and by EMU_MIDI_TerminalInput()
static pthread_mutex_t parser_mutex = PTHREAD_MUTEX_INITIALIZER;

static u8 num_data_bytes(u8 status)
{
  if( status < 0xf0 )
    return ((status & 0xf0) == 0xc0 || (status & 0xf0) == 0xd0) ? 1 : 2;
  switch( status ) {
  case 0xf1: case 0xf3: return 1;
  case 0xf2: return 2;
  default:   return 0;
  }
}

static void usb_emit(u8 cable, u8 cin, u8 b0, u8 b1, u8 b2)
{
  mios32_midi_package_t p;
  p.ALL = 0;
  p.type = cin;
  p.cable = cable;
  p.evnt0 = b0;
  p.evnt1 = b1;
  p.evnt2 = b2;
  usb_rx_put(p);
}

static void usb_parse_byte(u8 cable, u8 b)
{
  usb_parser_t *p = &usb_parser[cable];

  if( b >= 0xf8 ) { // realtime, doesn't affect anything else
    usb_emit(cable, 0xf, b, 0, 0);
    return;
  }

  if( b == 0xf0 ) {
    p->in_sysex = 1;
    p->sysex[0] = b;
    p->num_sysex = 1;
    p->status = 0;
    return;
  }

  if( b == 0xf7 ) {
    if( p->in_sysex ) {
      p->sysex[p->num_sysex++] = b;
      usb_emit(cable, 0x4 + p->num_sysex, // CIN 5/6/7: SysEx ends with 1/2/3 bytes
               p->sysex[0], p->num_sysex > 1 ? p->sysex[1] : 0, p->num_sysex > 2 ? p->sysex[2] : 0);
      p->in_sysex = 0;
      p->num_sysex = 0;
    }
    return;
  }

  if( b & 0x80 ) { // new status
    p->in_sysex = 0;
    p->status = b;
    p->num_data = 0;
    if( num_data_bytes(b) == 0 ) { // e.g. tune request
      if( b == 0xf6 )
        usb_emit(cable, 0x5, b, 0, 0);
      p->status = 0;
    }
    return;
  }

  // data byte
  if( p->in_sysex ) {
    p->sysex[p->num_sysex++] = b;
    if( p->num_sysex == 3 ) {
      usb_emit(cable, 0x4, p->sysex[0], p->sysex[1], p->sysex[2]);
      p->num_sysex = 0;
    }
  } else if( p->status ) {
    p->data[p->num_data++] = b;
    if( p->num_data == num_data_bytes(p->status) ) {
      u8 cin = (p->status < 0xf0) ? (p->status >> 4) : (p->num_data == 1 ? 0x2 : 0x3);
      usb_emit(cable, cin, p->status, p->data[0], p->num_data > 1 ? p->data[1] : 0);
      p->num_data = 0;
      if( p->status >= 0xf0 )
        p->status = 0; // no running status for system common messages
    }
  }
}


/////////////////////////////////////////////////////////////////////////////
// Debug output: SysEx F0 00 00 7E 32 <dev> 0D 40 <string> F7 sent to USB0
// is printed to stdout (in addition to sending it via ALSA)
/////////////////////////////////////////////////////////////////////////////
static u8 debug_sysex[1024];
static int debug_sysex_len;
static pthread_mutex_t debug_mutex = PTHREAD_MUTEX_INITIALIZER;

static void debug_capture_byte(u8 b)
{
  static const u8 header[] = { 0xf0, 0x00, 0x00, 0x7e, 0x32 };

  pthread_mutex_lock(&debug_mutex);
  if( b == 0xf0 )
    debug_sysex_len = 0;

  if( debug_sysex_len < (int)sizeof(debug_sysex) )
    debug_sysex[debug_sysex_len++] = b;

  if( b == 0xf7 ) {
    if( debug_output_enabled && debug_sysex_len >= 9 &&
        memcmp(debug_sysex, header, sizeof(header)) == 0 &&
        debug_sysex[6] == 0x0d && debug_sysex[7] == 0x40 ) {
      // the firmware pads the string with 0x00 bytes (ignored by MIOS Studio)
      // each message is a line in MIOS Studio, also without "\n"
      u8 last = 0;
      for(int i=8; i<debug_sysex_len-1; ++i)
        if( debug_sysex[i] ) {
          fputc(debug_sysex[i], stdout);
          last = debug_sysex[i];
        }
      if( last && last != '\n' )
        fputc('\n', stdout);
      fflush(stdout);
    }
    debug_sysex_len = 0;
  }
  pthread_mutex_unlock(&debug_mutex);
}

void EMU_MIDI_DebugOutputEnable(int enable)
{
  debug_output_enabled = enable;
}


/////////////////////////////////////////////////////////////////////////////
// Terminal input: a line is sent to the firmware like MIOS Studio does it
// (debug SysEx command 0x00 on USB0), processed by SEQ_TERMINAL_Parse()
/////////////////////////////////////////////////////////////////////////////
void EMU_MIDI_TerminalInput(const char *line)
{
  static const u8 header[] = { 0xf0, 0x00, 0x00, 0x7e, 0x32 };
  int i;

  pthread_mutex_lock(&parser_mutex); // keep the SysEx in one piece
  for(i=0; i<(int)sizeof(header); ++i)
    usb_parse_byte(0, header[i]);
  usb_parse_byte(0, MIOS32_MIDI_DeviceIDGet());
  usb_parse_byte(0, 0x0d); // debug command
  usb_parse_byte(0, 0x00); // input string

  for(; *line; ++line)
    if( *line == '\n' || (*line >= 0x20 && *line < 0x7f) )
      usb_parse_byte(0, (u8)*line);
  usb_parse_byte(0, '\n');
  usb_parse_byte(0, 0xf7);
  pthread_mutex_unlock(&parser_mutex);
}


/////////////////////////////////////////////////////////////////////////////
// ALSA output
/////////////////////////////////////////////////////////////////////////////
static _Atomic u32 tx_dropped; // events ALSA didn't accept

u32 EMU_MIDI_TxDroppedGet(void)
{
  return atomic_load(&tx_dropped);
}

static void alsa_send_bytes(int port_ix, const u8 *buffer, int len)
{
  snd_seq_event_t ev;

  tx_stats(port_ix, buffer, len);
  if( !seq )
    return;

  pthread_mutex_lock(&alsa_mutex);
  for(int i=0; i<len; ++i) {
    if( snd_midi_event_encode_byte(encoder[port_ix], buffer[i], &ev) == 1 ) {
      snd_seq_ev_set_source(&ev, seq_port[port_ix]);
      snd_seq_ev_set_subs(&ev);
      snd_seq_ev_set_direct(&ev);
      // non-blocking handle: -EAGAIN if a receiver doesn't read its events.
      // Not retried: measured with a stopped receiver, retrying saved no
      // event but delayed the sequencer; dropped events are counted instead
      int r = snd_seq_event_output_direct(seq, &ev);
      if( r < 0 && atomic_fetch_add(&tx_dropped, 1) == 0 )
        fprintf(stderr, "WARNING: MIDI OUT: ALSA didn't accept an event (%s) - see the statistics when quitting\n",
                snd_strerror(r));
    }
  }
  pthread_mutex_unlock(&alsa_mutex);
}


/////////////////////////////////////////////////////////////////////////////
// ALSA input thread
/////////////////////////////////////////////////////////////////////////////
static void handle_event(snd_seq_event_t *ev)
{
  int port_ix;
  u8 buffer[16];
  const u8 *data = buffer;
  long len;

  for(port_ix=0; port_ix<NUM_PORTS; ++port_ix)
    if( seq_port[port_ix] == ev->dest.port )
      break;
  if( port_ix >= NUM_PORTS )
    return;

  if( ev->type == SND_SEQ_EVENT_SYSEX ) {
    data = (const u8 *)ev->data.ext.ptr;
    len = ev->data.ext.len;
  } else {
    snd_midi_event_reset_decode(decoder);
    len = snd_midi_event_decode(decoder, buffer, sizeof(buffer), ev);
    if( len <= 0 )
      return; // not a MIDI event (e.g. port subscription notification)
  }

  if( port_ix >= FIRST_IIC ) {
    return; // OUT only (the ports have no write capability, just in case)
  } else if( port_ix < NUM_USB ) {
    pthread_mutex_lock(&parser_mutex);
    for(long i=0; i<len; ++i)
      usb_parse_byte(port_ix, data[i]);
    pthread_mutex_unlock(&parser_mutex);
  } else {
    for(long i=0; i<len; ++i)
      uart_rx_put(port_ix - NUM_USB, data[i]);
  }
}

static void *alsa_rx_thread(void *arg)
{
  int nfds = snd_seq_poll_descriptors_count(seq, POLLIN);
  struct pollfd fds[nfds + 1];

  snd_seq_poll_descriptors(seq, fds, nfds, POLLIN);
  fds[nfds].fd = stop_pipe[0];
  fds[nfds].events = POLLIN;

  while( 1 ) {
    if( poll(fds, nfds + 1, -1) < 0 )
      continue;
    if( fds[nfds].revents )
      break; // EMU_MIDI_Exit()

    // the lock is taken per event: senders (sequencer thread) don't have to
    // wait until a whole burst of incoming events is processed
    while( 1 ) {
      snd_seq_event_t *ev;
      pthread_mutex_lock(&alsa_mutex);
      int status = snd_seq_event_input(seq, &ev);
      if( status >= 0 && ev )
        handle_event(ev); // ev belongs to the handle: process before unlocking
      pthread_mutex_unlock(&alsa_mutex);
      if( status < 0 && status != -ENOSPC )
        break; // -EAGAIN: no more events
    }
  }

  return NULL;
}


/////////////////////////////////////////////////////////////////////////////
// Init / Exit
/////////////////////////////////////////////////////////////////////////////
s32 EMU_MIDI_Init(const char *client_name)
{
  int i;
  const unsigned caps = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ |
                        SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE | SND_SEQ_PORT_CAP_DUPLEX;
  const unsigned type = SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION;

  if( snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0 ) {
    fprintf(stderr, "WARNING: ALSA sequencer not available (is the snd-seq kernel module loaded?) - running without MIDI\n");
    seq = NULL;
    return -1;
  }

  snd_seq_set_client_name(seq, client_name);
  seq_client = snd_seq_client_id(seq);

  for(i=0; i<NUM_PORTS; ++i) {
    char name[32];
    unsigned port_caps = caps;
    if( i < NUM_USB )
      snprintf(name, sizeof(name), "USB%d", i + 1);
    else if( i < FIRST_IIC )
      snprintf(name, sizeof(name), "IN%d/OUT%d", i - NUM_USB + 1, i - NUM_USB + 1);
    else {
      snprintf(name, sizeof(name), "IIC%d", i - FIRST_IIC + 1);
      port_caps = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ;
    }

    seq_port[i] = snd_seq_create_simple_port(seq, name, port_caps, type);
    if( seq_port[i] < 0 || snd_midi_event_new(SYSEX_ENCODER_SIZE, &encoder[i]) < 0 ) {
      fprintf(stderr, "WARNING: failed to create ALSA port %s - running without MIDI\n", name);
      EMU_MIDI_Exit();
      return -1;
    }
  }

  if( snd_midi_event_new(16, &decoder) < 0 ) {
    EMU_MIDI_Exit();
    return -1;
  }
  snd_midi_event_no_status(decoder, 1); // always send the complete message

  if( pipe(stop_pipe) < 0 || pthread_create(&rx_thread, NULL, alsa_rx_thread, NULL) != 0 ) {
    EMU_MIDI_Exit();
    return -1;
  }
  rx_thread_running = 1;

  printf("MIDI: ALSA client %d \"%s\" (ports USB1..4, IN1/OUT1..IN4/OUT4, IIC1..4)\n", seq_client, client_name);
  return 0;
}

void EMU_MIDI_Exit(void)
{
  int i;

  if( rx_thread_running ) {
    if( write(stop_pipe[1], "x", 1) < 0 ) {}
    pthread_join(rx_thread, NULL);
    rx_thread_running = 0;
  }
  if( stop_pipe[0] >= 0 ) {
    close(stop_pipe[0]);
    close(stop_pipe[1]);
    stop_pipe[0] = stop_pipe[1] = -1;
  }

  for(i=0; i<NUM_PORTS; ++i)
    if( encoder[i] ) {
      snd_midi_event_free(encoder[i]);
      encoder[i] = NULL;
    }
  if( decoder ) {
    snd_midi_event_free(decoder);
    decoder = NULL;
  }
  if( seq ) {
    snd_seq_close(seq);
    seq = NULL;
  }
}


/////////////////////////////////////////////////////////////////////////////
// MIOS32_UART (used by mios32_uart_midi.c)
/////////////////////////////////////////////////////////////////////////////
s32 MIOS32_UART_Init(u32 mode)
{
  return 0;
}

s32 MIOS32_UART_IsAssignedToMIDI(u8 uart)
{
  return uart < NUM_UART;
}

s32 MIOS32_UART_RxBufferGet(u8 uart)
{
  s32 b = -2; // no new byte

  if( uart >= NUM_UART )
    return -1;

  pthread_mutex_lock(&rx_mutex);
  if( uart_rx_size[uart] ) {
    b = uart_rx_buffer[uart][uart_rx_tail[uart]];
    uart_rx_tail[uart] = (uart_rx_tail[uart] + 1) % UART_RX_BUFFER_SIZE;
    --uart_rx_size[uart];
  }
  pthread_mutex_unlock(&rx_mutex);

  return b;
}

s32 MIOS32_UART_TxBufferPutMore(u8 uart, u8 *buffer, u16 len)
{
  if( uart >= NUM_UART )
    return -1;
  alsa_send_bytes(NUM_USB + uart, buffer, len);
  return 0;
}


/////////////////////////////////////////////////////////////////////////////
// MIOS32_USB_MIDI (used by mios32_midi.c)
/////////////////////////////////////////////////////////////////////////////
static const u8 cin_len[16] = { 3, 3, 2, 3, 3, 1, 2, 3, 3, 3, 3, 3, 2, 2, 3, 1 };

s32 MIOS32_USB_MIDI_Init(u32 mode)                   { return 0; }
s32 MIOS32_USB_MIDI_ChangeConnectionState(u8 connected) { return 0; }
s32 MIOS32_USB_MIDI_CheckAvailable(u8 cable)         { return cable < NUM_USB; }
s32 MIOS32_USB_MIDI_Periodic_mS(void)                { return 0; }
s32 MIOS32_USB_ForceSingleUSB(void)                  { return 0; } // all 4 USB ports are available

s32 MIOS32_USB_MIDI_PackageSend_NonBlocking(mios32_midi_package_t package)
{
  u8 cable = package.cable;
  u8 bytes[3] = { package.evnt0, package.evnt1, package.evnt2 };
  int len = cin_len[package.type];

  if( cable >= NUM_USB )
    return -1;
  if( package.type < 2 )
    return 0; // reserved CINs

  if( cable == 0 )
    for(int i=0; i<len; ++i)
      debug_capture_byte(bytes[i]);

  alsa_send_bytes(cable, bytes, len);
  return 0;
}

s32 MIOS32_USB_MIDI_PackageSend(mios32_midi_package_t package)
{
  return MIOS32_USB_MIDI_PackageSend_NonBlocking(package);
}

s32 MIOS32_USB_MIDI_PackageReceive(mios32_midi_package_t *package)
{
  s32 status = -1; // no package

  pthread_mutex_lock(&rx_mutex);
  if( usb_rx_size ) {
    *package = usb_rx_buffer[usb_rx_tail];
    usb_rx_tail = (usb_rx_tail + 1) % USB_RX_BUFFER_SIZE;
    --usb_rx_size;
    status = 0;
  }
  pthread_mutex_unlock(&rx_mutex);

  return status;
}


/////////////////////////////////////////////////////////////////////////////
// MIOS32_IIC_MIDI (used by mios32_midi.c): OUT only, like MBHP_IIC_MIDI
// modules with the firmware's configuration (MIOS32_IIC_MIDIx_ENABLED 1)
/////////////////////////////////////////////////////////////////////////////
static u8 iic_rs_optimisation[NUM_IIC];

s32 MIOS32_IIC_MIDI_Init(u32 mode)                   { return 0; }
s32 MIOS32_IIC_MIDI_ScanInterfaces(void)             { return 0; }
s32 MIOS32_IIC_MIDI_CheckAvailable(u8 iic_port)      { return iic_port < NUM_IIC; }
s32 MIOS32_IIC_MIDI_Periodic_mS(void)                { return 0; }
s32 MIOS32_IIC_MIDI_RS_Reset(u8 iic_port)            { return iic_port < NUM_IIC ? 0 : -1; }

s32 MIOS32_IIC_MIDI_RS_OptimisationSet(u8 iic_port, u8 enable)
{
  if( iic_port >= NUM_IIC )
    return -1;
  iic_rs_optimisation[iic_port] = enable;
  return 0;
}

s32 MIOS32_IIC_MIDI_RS_OptimisationGet(u8 iic_port)
{
  return iic_port < NUM_IIC ? iic_rs_optimisation[iic_port] : -1;
}

s32 MIOS32_IIC_MIDI_PackageSend_NonBlocking(u8 iic_port, mios32_midi_package_t package)
{
  u8 bytes[3] = { package.evnt0, package.evnt1, package.evnt2 };

  if( iic_port >= NUM_IIC )
    return -1;
  if( package.type < 2 )
    return 0; // reserved CINs
  alsa_send_bytes(FIRST_IIC + iic_port, bytes, cin_len[package.type]);
  return 0;
}

s32 MIOS32_IIC_MIDI_PackageSend(u8 iic_port, mios32_midi_package_t package)
{
  return MIOS32_IIC_MIDI_PackageSend_NonBlocking(iic_port, package);
}

s32 MIOS32_IIC_MIDI_PackageReceive_NonBlocking(u8 iic_port, mios32_midi_package_t *package)
{
  return -1; // OUT only
}

s32 MIOS32_IIC_MIDI_PackageReceive(u8 iic_port, mios32_midi_package_t *package)
{
  return -1; // OUT only
}
