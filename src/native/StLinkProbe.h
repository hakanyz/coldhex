#pragma once

#include "DebugProbe.h"
#include "UsbPipe.h"

#include <initializer_list>
#include <memory>
#include <vector>

namespace native {

// ST-Link V2, V2-1 and V3. ST does not document the USB commands; they are known from open-source
// tools (checked against probe-rs, which is under the MIT or Apache-2.0 licence).
class StLinkProbe : public DebugProbe {
public:
    explicit StLinkProbe(std::unique_ptr<UsbPipe> pipe);
    ~StLinkProbe() override;

    std::string name() const override;
    std::string firmware() const override;
    std::optional<double> targetVoltage() override;
    uint32_t setSpeed(uint32_t khz) override;
    void attach() override;
    void detach() override;
    void setReset(bool asserted) override;

    uint32_t readDp(uint8_t address) override;
    void writeDp(uint8_t address, uint32_t value) override;
    uint32_t readAp(uint8_t ap, uint8_t address) override;
    void writeAp(uint8_t ap, uint8_t address, uint32_t value) override;
    void useMemoryPort(const MemoryPort& port) override { m_memoryPort = port.number; }
    void readMemory(uint32_t address, uint32_t* words, size_t count) override;
    void writeMemory(uint32_t address, const uint32_t* words, size_t count) override;
    void writeHalfword(uint32_t address, uint16_t value) override;

    // What a status byte of the probe means.
    static ProbeError statusError(uint8_t status);

private:
    using Bytes = std::vector<uint8_t>;

    // Sends a command and reads `answerSize` bytes back (0 = the command has no answer).
    Bytes exchange(const Bytes& command, size_t answerSize);
    // Same for debug commands, whose answer starts with a status byte; repeats while the chip is busy.
    Bytes debugCommand(const Bytes& command, size_t answerSize);
    void checkMemoryAccess();
    void clearStickyErrors();
    void leaveCurrentMode();
    void openAccessPort(uint8_t ap);
    uint32_t readRegister(uint16_t port, uint8_t address);
    void writeRegister(uint16_t port, uint8_t address, uint32_t value);

    std::unique_ptr<UsbPipe> m_pipe;
    int m_hardware = 0;   // 2 or 3
    int m_debugVersion = 0;  // the number after the J in "V2J37"
    bool m_attached = false;
    uint32_t m_speedKhz = 1000;
    std::vector<uint8_t> m_openPorts;
    uint8_t m_memoryPort = 0;  // the ST-Link finds out by itself whether an access has to be secure
};

}  // namespace native
