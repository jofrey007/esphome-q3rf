#pragma once

#include "esphome/core/component.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/spi/spi.h"
#include <array>
#include <cstring>

namespace esphome {
namespace q3rf {

// Buffer sizes (in bytes) for the individual phases of a session.
// WAKE : 26 pulses = 52 chips              -> 7 bytes
// CMD  : 10 preamble chips + 40 bits * 3   -> 17 bytes
// CCMD :  9 preamble chips + 56 bits * 3   -> 23 bytes
static const size_t Q3RF_WAKE_LEN = 7;
static const size_t Q3RF_CMD_LEN = 17;
static const size_t Q3RF_CCMD_LEN = 23;

class Q3RFSwitch : public switch_::Switch,
                   public PollingComponent,
                   public spi::SPIDevice<spi::BIT_ORDER_MSB_FIRST, spi::CLOCK_POLARITY_LOW, spi::CLOCK_PHASE_LEADING,
                                         spi::DATA_RATE_1MHZ> {
 public:
  Q3RFSwitch() : PollingComponent(1000) {}

  void setup() override;
  void write_state(bool state) override;
  void dump_config() override;
  void update() override;

  void set_frequency(uint32_t freq_reg) { this->freq_reg_ = freq_reg; }
  void set_resend_interval(uint32_t v) { this->resend_interval_ = v; }
  void set_turn_on_watchdog_interval(uint32_t v) { this->watchdog_interval_ = v; }
  void set_cmd_on(std::array<uint8_t, 5> d) { memcpy(this->cmd_on_, d.data(), 5); }
  void set_cmd_off(std::array<uint8_t, 5> d) { memcpy(this->cmd_off_, d.data(), 5); }
  void set_ccmd_on(std::array<uint8_t, 7> d) { memcpy(this->ccmd_on_, d.data(), 7); }
  void set_ccmd_off(std::array<uint8_t, 7> d) { memcpy(this->ccmd_off_, d.data(), 7); }

 protected:
  uint32_t freq_reg_ = 0x2165E8;  // 868,350 MHz
  uint32_t resend_interval_ = 60000;
  uint32_t watchdog_interval_ = 0;

  uint8_t cmd_on_[5]{}, cmd_off_[5]{};
  uint8_t ccmd_on_[7]{}, ccmd_off_[7]{};

  // pre-compiled chip streams handed to the modem
  uint8_t wake_[Q3RF_WAKE_LEN]{};
  uint8_t cmd_on_bits_[Q3RF_CMD_LEN]{}, cmd_off_bits_[Q3RF_CMD_LEN]{};
  uint8_t ccmd_on_bits_[Q3RF_CCMD_LEN]{}, ccmd_off_bits_[Q3RF_CCMD_LEN]{};

  bool initialized_ = false;
  bool state_ = false;
  bool pending_send_ = false;
  uint32_t last_msg_time_ = 0;
  uint32_t last_turn_on_time_ = 0;
  uint8_t errors_ = 0;

  bool reset_cc_();
  void strobe_(uint8_t cmd);
  void read_reg_(uint8_t reg, uint8_t *value);
  void read_config_reg_(uint8_t reg, uint8_t *value);
  void write_config_reg_(uint8_t reg, uint8_t value);
  bool transmit_(const uint8_t *data, size_t len, uint8_t mdmcfg4, uint8_t mdmcfg3);
  void compile_all_();
  bool send_session_(bool on);
};

}  // namespace q3rf
}  // namespace esphome
