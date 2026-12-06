#include "esphome/core/log.h"
#include "q3rf.h"
#include <cstring>

namespace esphome {
namespace q3rf {

static const char *const TAG = "q3rf.switch";

// --- CC1101 command strobes ---
static const uint8_t CMD_SRES = 0x30;
static const uint8_t CMD_STX = 0x35;
static const uint8_t CMD_SIDLE = 0x36;
static const uint8_t CMD_SFRX = 0x3a;
static const uint8_t CMD_SFTX = 0x3b;

// --- status registers ---
static const uint8_t REG_PARTNUM = 0xf0;
static const uint8_t REG_VERSION = 0xf1;
static const uint8_t SREG_MARCSTATE = 0xf5;

// --- configuration registers ---
static const uint8_t CREG_FIFOTHR = 0x03;
static const uint8_t CREG_PKTLEN = 0x06;
static const uint8_t CREG_PKTCTRL1 = 0x07;
static const uint8_t CREG_PKTCTRL0 = 0x08;
static const uint8_t CREG_FREQ2 = 0x0d;
static const uint8_t CREG_FREQ1 = 0x0e;
static const uint8_t CREG_FREQ0 = 0x0f;
static const uint8_t CREG_MDMCFG4 = 0x10;
static const uint8_t CREG_MDMCFG3 = 0x11;
static const uint8_t CREG_MDMCFG2 = 0x12;
static const uint8_t CREG_MDMCFG1 = 0x13;
static const uint8_t CREG_MDMCFG0 = 0x14;
static const uint8_t CREG_MCSM0 = 0x18;
static const uint8_t CREG_FOCCFG = 0x19;
static const uint8_t CREG_FREND0 = 0x22;

static const uint8_t PATABLE_BURST_WRITE = 0x7e;
static const uint8_t FIFO_TX_BURST = 0x7f;

static const uint8_t MARCSTATE_TX = 0x13;
static const uint8_t MARCSTATE_TX_END = 0x14;
static const uint8_t MARCSTATE_RXTX_SWITCH = 0x15;

// Symbol rates (measured on an original Q3RF thermostat):
//   WAKE 2287 Bd = 437 us/chip, CMD 2480 Bd = 403 us, CCMD 4389 Bd = 228 us
static const uint8_t RATE_WAKE_M4 = 0xf6, RATE_WAKE_M3 = 0x71;
static const uint8_t RATE_CMD_M4 = 0xf6, RATE_CMD_M3 = 0x90;
static const uint8_t RATE_CCMD_M4 = 0xf7, RATE_CCMD_M3 = 0x62;

// Repeat counts within one session (measured).
static const uint8_t CMD_REPEATS = 4;
static const uint8_t CCMD_REPEATS = 4;

// Static part of the modem configuration. PKTLEN and MDMCFG4/3 are rewritten
// before every phase, so they are not listed here.
static const uint8_t REG_CONFIG[] = {
    CREG_FIFOTHR,  0x00,  //
    CREG_PKTCTRL1, 0x00,  // no address check, no RSSI/LQI appended
    CREG_PKTCTRL0, 0x00,  // FIXED packet length, no CRC, no whitening
    CREG_MDMCFG2,  0x30,  // ASK/OOK, DC filter, no Manchester, no preamble/sync
    CREG_MDMCFG1,  0x00,  //
    CREG_MDMCFG0,  0xf8,  //
    CREG_MCSM0,    0x10,  // auto-calibrate on IDLE -> TX
    CREG_FOCCFG,   0x00,  // ASK/OOK has no frequency offset compensation
    CREG_FREND0,   0x11,  // PATABLE index 1
};

// 0xc0 = maximum output power
static const uint8_t PA_TABLE[] = {0x00, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

// ---------------------------------------------------------------------------
// Helper for assembling the chip stream (MSB first).
// ---------------------------------------------------------------------------
namespace {

class BitWriter {
 public:
  BitWriter(uint8_t *buf, size_t len) : buf_(buf), len_(len) { memset(buf, 0, len); }
  void push(bool bit) {
    if (pos_ >= len_ * 8)
      return;
    if (bit)
      buf_[pos_ / 8] |= 0x80 >> (pos_ % 8);
    pos_++;
  }
  void push_str(const char *s) {
    for (; *s; s++)
      this->push(*s == '1');
  }
  size_t bits() const { return pos_; }

 private:
  uint8_t *buf_;
  size_t len_;
  size_t pos_ = 0;
};

// Encodes data bytes into chips. In CMD, 0 = "100" and 1 = "110";
// in CCMD, 0 = "001" and 1 = "011". In both cases the rule is the same:
// a HIGH one unit long is a 0, a HIGH two units long is a 1.
void encode_payload(BitWriter &w, const uint8_t *data, size_t nbits, const char *zero, const char *one) {
  for (size_t i = 0; i < nbits; i++) {
    bool bit = (data[i / 8] >> (7 - (i % 8))) & 1;
    w.push_str(bit ? one : zero);
  }
}

}  // namespace

// ---------------------------------------------------------------------------

void Q3RFSwitch::compile_all_() {
  // WAKE: 26 pulses at 50 % duty cycle -> "10" x 26
  {
    BitWriter w(this->wake_, Q3RF_WAKE_LEN);
    for (int i = 0; i < 26; i++)
      w.push_str("10");
  }

  // CMD: preamble "1111100000" (5 + 5 units) + 40 data bits
  struct {
    const uint8_t *src;
    uint8_t *dst;
  } cmds[] = {{this->cmd_on_, this->cmd_on_bits_}, {this->cmd_off_, this->cmd_off_bits_}};
  for (auto &c : cmds) {
    BitWriter w(c.dst, Q3RF_CMD_LEN);
    w.push_str("1111100000");
    encode_payload(w, c.src, 40, "100", "110");
  }

  // CCMD: preamble "111000111" + 56 data bits
  struct {
    const uint8_t *src;
    uint8_t *dst;
  } ccmds[] = {{this->ccmd_on_, this->ccmd_on_bits_}, {this->ccmd_off_, this->ccmd_off_bits_}};
  for (auto &c : ccmds) {
    BitWriter w(c.dst, Q3RF_CCMD_LEN);
    w.push_str("111000111");
    encode_payload(w, c.src, 56, "001", "011");
  }
}

void Q3RFSwitch::setup() {
  this->compile_all_();
  this->spi_setup();

  if (this->reset_cc_()) {
    ESP_LOGI(TAG, "CC1101 initialized.");
    this->initialized_ = true;
    // turn heating off on boot so the state is known
    this->state_ = false;
    this->pending_send_ = true;
    this->publish_state(false);
  } else {
    ESP_LOGE(TAG, "CC1101 initialization failed.");
    this->mark_failed();
  }
}

bool Q3RFSwitch::reset_cc_() {
  // Reset sequence from the CC1101 datasheet (p. 45)
  this->disable();
  delayMicroseconds(5);
  this->enable();
  delayMicroseconds(10);
  this->disable();
  delayMicroseconds(41);
  this->strobe_(CMD_SRES);
  delay(1);

  uint8_t partnum, version;
  this->read_reg_(REG_PARTNUM, &partnum);
  this->read_reg_(REG_VERSION, &version);
  ESP_LOGI(TAG, "CC1101 partnum: %02x, version: %02x", partnum, version);
  if (version == 0x00 || version == 0xff) {
    ESP_LOGE(TAG, "CC1101 not responding - check the SPI wiring and the 3.3 V supply.");
    return false;
  }

  uint8_t verify;
  for (size_t i = 0; i < sizeof(REG_CONFIG); i += 2) {
    this->write_config_reg_(REG_CONFIG[i], REG_CONFIG[i + 1]);
    this->read_config_reg_(REG_CONFIG[i], &verify);
    if (verify != REG_CONFIG[i + 1]) {
      ESP_LOGE(TAG, "Register %02x write failed (wrote %02x, read back %02x)", REG_CONFIG[i], REG_CONFIG[i + 1],
               verify);
      return false;
    }
  }

  this->write_config_reg_(CREG_FREQ2, (this->freq_reg_ >> 16) & 0xff);
  this->write_config_reg_(CREG_FREQ1, (this->freq_reg_ >> 8) & 0xff);
  this->write_config_reg_(CREG_FREQ0, this->freq_reg_ & 0xff);

  uint8_t pa[sizeof(PA_TABLE)];
  memcpy(pa, PA_TABLE, sizeof(PA_TABLE));
  this->enable();
  this->write_byte(PATABLE_BURST_WRITE);
  this->write_array(pa, sizeof(pa));
  this->disable();

  return true;
}

void Q3RFSwitch::strobe_(uint8_t cmd) {
  this->enable();
  this->transfer_byte(cmd);
  this->disable();
}

void Q3RFSwitch::read_reg_(uint8_t reg, uint8_t *value) {
  this->enable();
  this->transfer_byte(reg);
  *value = this->transfer_byte(0);
  this->disable();
}

void Q3RFSwitch::read_config_reg_(uint8_t reg, uint8_t *value) { this->read_reg_(reg + 0x80, value); }

void Q3RFSwitch::write_config_reg_(uint8_t reg, uint8_t value) {
  this->enable();
  this->transfer_byte(reg);
  this->transfer_byte(value);
  this->disable();
}

bool Q3RFSwitch::transmit_(const uint8_t *data, size_t len, uint8_t mdmcfg4, uint8_t mdmcfg3) {
  this->strobe_(CMD_SIDLE);
  this->write_config_reg_(CREG_MDMCFG4, mdmcfg4);
  this->write_config_reg_(CREG_MDMCFG3, mdmcfg3);
  this->write_config_reg_(CREG_PKTLEN, (uint8_t) len);

  this->strobe_(CMD_SFRX);
  this->strobe_(CMD_SFTX);

  uint8_t buf[64];
  memcpy(buf, data, len);
  this->enable();
  this->write_byte(FIFO_TX_BURST);
  this->write_array(buf, len);
  this->disable();

  this->strobe_(CMD_STX);

  // After STX the modem first calibrates the synthesizer (STARTCAL = 0x08) and
  // only then enters TX. So we must not check MARCSTATE right away; instead we
  // wait until the transmission actually starts and then finishes.
  uint8_t state = 0;
  bool tx_seen = false;
  uint32_t start = millis();
  while (millis() - start < 250) {
    this->read_reg_(SREG_MARCSTATE, &state);
    state &= 0x1f;
    if (state == MARCSTATE_TX || state == MARCSTATE_TX_END || state == MARCSTATE_RXTX_SWITCH)
      tx_seen = true;
    else if (tx_seen && state == 0x01)  // back in IDLE => packet was sent
      break;
    delay(1);
  }
  this->strobe_(CMD_SIDLE);

  if (!tx_seen) {
    ESP_LOGW(TAG, "CC1101 never reached TX (last state 0x%02x)", state);
    return false;
  }
  return true;
}

bool Q3RFSwitch::send_session_(bool on) {
  if (!this->initialized_)
    return false;

  const uint8_t *cmd = on ? this->cmd_on_bits_ : this->cmd_off_bits_;
  const uint8_t *ccmd = on ? this->ccmd_on_bits_ : this->ccmd_off_bits_;
  bool ok = true;

  ok &= this->transmit_(this->wake_, Q3RF_WAKE_LEN, RATE_WAKE_M4, RATE_WAKE_M3);
  delay(2);
  for (uint8_t i = 0; i < CMD_REPEATS; i++) {
    ok &= this->transmit_(cmd, Q3RF_CMD_LEN, RATE_CMD_M4, RATE_CMD_M3);
    delay(1);
  }
  for (uint8_t i = 0; i < CCMD_REPEATS; i++) {
    ok &= this->transmit_(ccmd, Q3RF_CCMD_LEN, RATE_CCMD_M4, RATE_CCMD_M3);
    delay(1);
  }

  ESP_LOGD(TAG, "Sent: HEAT %s%s", on ? "ON" : "OFF", ok ? "" : " (with errors)");
  return ok;
}

void Q3RFSwitch::write_state(bool state) {
  this->state_ = state;
  this->pending_send_ = true;
  if (state)
    this->last_turn_on_time_ = millis();
  this->publish_state(state);
}

void Q3RFSwitch::update() {
  if (!this->initialized_)
    return;

  uint32_t now = millis();

  // Watchdog: if the controller stops refreshing the "on" command, turn off.
  if (this->state_ && this->watchdog_interval_ > 0 && now - this->last_turn_on_time_ > this->watchdog_interval_) {
    ESP_LOGW(TAG, "Watchdog: turning heating off.");
    this->state_ = false;
    this->pending_send_ = true;
    this->publish_state(false);
  }

  if (this->pending_send_ || now - this->last_msg_time_ > this->resend_interval_) {
    this->pending_send_ = false;
    this->last_msg_time_ = now;
    if (!this->send_session_(this->state_)) {
      if (++this->errors_ >= 3) {
        ESP_LOGW(TAG, "Repeated transmit errors, resetting CC1101.");
        this->errors_ = 0;
        this->reset_cc_();
      }
    } else {
      this->errors_ = 0;
    }
  }
}

void Q3RFSwitch::dump_config() {
  ESP_LOGCONFIG(TAG, "Q3RF:");
  LOG_PIN("  CS Pin: ", this->cs_);
  ESP_LOGCONFIG(TAG, "  Frequency: 0x%06X (~%.3f MHz)", this->freq_reg_, this->freq_reg_ * (26.0 / 65536.0));
  ESP_LOGCONFIG(TAG, "  Resend interval: %u ms", this->resend_interval_);
  ESP_LOGCONFIG(TAG, "  Watchdog: %u ms", this->watchdog_interval_);
  ESP_LOGCONFIG(TAG, "  CMD  ON:  %02X %02X %02X %02X %02X", this->cmd_on_[0], this->cmd_on_[1], this->cmd_on_[2],
                this->cmd_on_[3], this->cmd_on_[4]);
  ESP_LOGCONFIG(TAG, "  CMD  OFF: %02X %02X %02X %02X %02X", this->cmd_off_[0], this->cmd_off_[1], this->cmd_off_[2],
                this->cmd_off_[3], this->cmd_off_[4]);
}

}  // namespace q3rf
}  // namespace esphome
