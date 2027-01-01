#pragma once

#include "DebugProbe.h"
#include "UsbPipe.h"

#include <memory>
#include <vector>

namespace native {

// CMSIS-DAP probes, after ARM's public CMSIS-DAP specification. The commands of v1 (USB HID) and v2
// (USB bulk) are the same; the pipe takes care of the difference.
class CmsisDapProbe : public DebugProbe {
public:
    CmsisDapProbe(std::unique_ptr<UsbPipe> pipe, const std::string& usbName);
    ~CmsisDapProbe() override;

    std::string name() const override { return m_name; }
    std::string firmware() const override { return m_firmware; }
    std::optional<double> targetVoltage() override { return std::nullopt; }  // no such command
    uint32_t setSpeed(uint32_t khz) override;
    void attach() override;
    void detach() override;
    void setReset(bool asserted) override;
    void useTarget(uint32_t targetSelect) override { m_targetSelect = targetSelect; }
    void resetWithLinesHigh() override;

    uint32_t readDp(uint8_t address) override;
    void writeDp(uint8_t address, uint32_t value) override;
    uint32_t readAp(uint8_t ap, uint8_t address) override;
    void writeAp(uint8_t ap, uint8_t address, uint32_t value) override;
    void useMemoryPort(const MemoryPort& port) override;
    void readMemory(uint32_t address, uint32_t* words, size_t count) override;
    void writeMemory(uint32_t address, const uint32_t* words, size_t count) override;
    void writeHalfword(uint32_t address, uint16_t value) override;
    std::vector<uint32_t> accessWords(const std::vector<WordAccess>& accesses) override;

private:
    using Bytes = std::vector<uint8_t>;

    // Sends a command; the answer must start with the same command byte and have `minimumSize` bytes.
    // `expectedSize` is needed for answers that can be longer than one USB packet.
    Bytes command(const Bytes& request, size_t minimumSize, size_t expectedSize = 0);
    void expectOk(const Bytes& request, const char* what);
    std::string infoText(uint8_t id);
    void connectPort();
    void sendBits(const Bytes& bits, int count);
    // One register access; `request` is the request byte of DAP_Transfer.
    uint32_t transfer(uint8_t request, uint32_t value);
    // Several register accesses in one USB message, which is much faster than one by one. Returns
    // the values of the reads. At most 10 at a time: they have to fit into a USB packet of 64 bytes.
    struct Access {
        uint8_t request;
        uint32_t value;  // for writes
    };
    std::vector<uint32_t> transferAll(const std::vector<Access>& accesses);
    void checkAcknowledge(uint8_t answer);
    void selectBank(uint8_t ap, uint8_t address);
    void select(uint32_t value);
    void selectMemoryPort(uint8_t address);
    uint32_t readMemoryPort(uint8_t address);
    void writeMemoryPort(uint8_t address, uint32_t value);
    void sendLineReset();
    void wakeFromDormant();
    void readId();
    void prepareMemoryAccess();
    bool addressIsSet(uint32_t address) const;

    std::unique_ptr<UsbPipe> m_pipe;
    std::string m_name;
    std::string m_firmware;
    size_t m_packetSize = 64;
    uint32_t m_speedKhz = 1000;
    bool m_portOpen = false;
    std::optional<uint32_t> m_select;  // the DP SELECT value the chip has now
    uint32_t m_targetSelect = 0;
    MemoryPort m_memoryPort;
    uint32_t m_security = 0;           // CSW bit for accesses that are not secure, when needed
    bool m_wordAccess = false;         // the memory port is set to 32-bit access with counting addresses
    std::optional<uint32_t> m_nextAddress;  // where the chip's own address counter stands
};

}  // namespace native
