#include "CmsisDapProbe.h"

#include <algorithm>
#include <chrono>
#include <thread>

namespace native {
namespace {

constexpr uint8_t DAP_INFO = 0x00;
constexpr uint8_t DAP_CONNECT = 0x02;
constexpr uint8_t DAP_DISCONNECT = 0x03;
constexpr uint8_t DAP_TRANSFER_CONFIGURE = 0x04;
constexpr uint8_t DAP_TRANSFER = 0x05;
constexpr uint8_t DAP_TRANSFER_BLOCK = 0x06;
constexpr uint8_t DAP_SWJ_PINS = 0x10;
constexpr uint8_t DAP_SWJ_CLOCK = 0x11;
constexpr uint8_t DAP_SWJ_SEQUENCE = 0x12;
constexpr uint8_t DAP_SWD_CONFIGURE = 0x13;

constexpr uint8_t kPortSwd = 1;
constexpr uint8_t kPinReset = 0x80;

// Bits of the request byte of a transfer; bits 2 and 3 are the register address.
constexpr uint8_t kAccessPort = 0x01;
constexpr uint8_t kRead = 0x02;

// Debug port registers.
constexpr uint8_t DP_ABORT = 0x00;
constexpr uint8_t DP_IDCODE = 0x00;
constexpr uint8_t DP_CTRL_STAT = 0x04;
constexpr uint8_t DP_SELECT = 0x08;
constexpr uint8_t DP_RDBUFF = 0x0C;
constexpr uint32_t kClearErrors = 0x1E;
constexpr uint32_t kPowerRequest = 0x50000000;
constexpr uint32_t kPowerReady = 0xA0000000;

// Memory access port registers.
constexpr uint8_t AP_CSW = 0x00;
constexpr uint8_t AP_TAR = 0x04;
constexpr uint8_t AP_DRW = 0x0C;
// 32-bit accesses, the address counts up after each, as a privileged debugger.
constexpr uint32_t kWordAccess = 0x23000012;
constexpr uint32_t kHalfwordAccess = 0x23000001;  // 16-bit, the address does not count
constexpr uint32_t kSecureAllowed = 1u << 23;  // the chip lets the debugger make secure accesses
constexpr uint32_t kNotSecure = 1u << 30;
constexpr uint32_t kAddressWindow = 1024;  // the address counts up only inside such a block

void appendWord(std::vector<uint8_t>& out, uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t(value >> (8 * i)));
}

uint32_t wordAt(const std::vector<uint8_t>& data, size_t offset) {
    return uint32_t(data[offset]) | uint32_t(data[offset + 1]) << 8 | uint32_t(data[offset + 2]) << 16
           | uint32_t(data[offset + 3]) << 24;
}

}  // namespace

CmsisDapProbe::CmsisDapProbe(std::unique_ptr<UsbPipe> pipe, const std::string& usbName)
    : m_pipe(std::move(pipe)), m_name(usbName) {
    const Bytes size = command({DAP_INFO, 0xFF}, 2);
    if (size[1] == 2 && size.size() >= 4) m_packetSize = std::max<size_t>(64, size[2] | size[3] << 8);
    const size_t limit = m_pipe->largestMessage();
    if (limit != 0) m_packetSize = std::min(m_packetSize, limit);

    const std::string product = infoText(0x02);
    if (!product.empty()) m_name = product;
    m_firmware = infoText(0x09);                         // version of the probe's own firmware
    if (m_firmware.empty()) m_firmware = infoText(0x04);  // version of the CMSIS-DAP protocol
}

CmsisDapProbe::~CmsisDapProbe() {
    try {
        detach();
    } catch (const ProbeError&) {
        // Unplugged: nothing left to clean up.
    }
}

CmsisDapProbe::Bytes CmsisDapProbe::command(const Bytes& request, size_t minimumSize, size_t expectedSize) {
    m_pipe->write(request.data(), request.size());
    // A USB read ends when the buffer is full or a packet is not full. An answer of exactly 64 bytes
    // is a full packet, so a larger buffer would make the read wait for more that never comes.
    Bytes answer(expectedSize == 0 ? m_packetSize : (expectedSize + 63) / 64 * 64);
    answer.resize(m_pipe->read(answer.data(), answer.size()));
    if (answer.size() < minimumSize || answer.empty() || answer[0] != request[0]) {
        throw ProbeError(ProbeError::Kind::Protocol, "the CMSIS-DAP probe sent an unexpected answer");
    }
    return answer;
}

void CmsisDapProbe::expectOk(const Bytes& request, const char* what) {
    if (command(request, 2)[1] != 0) {
        throw ProbeError(ProbeError::Kind::Unsupported, std::string("the CMSIS-DAP probe refused to ") + what);
    }
}

std::string CmsisDapProbe::infoText(uint8_t id) {
    const Bytes answer = command({DAP_INFO, id}, 2);
    const size_t length = std::min<size_t>(answer[1], answer.size() - 2);
    std::string text(answer.begin() + 2, answer.begin() + 2 + long(length));
    return text.substr(0, text.find('\0'));
}

uint32_t CmsisDapProbe::setSpeed(uint32_t khz) {
    m_speedKhz = std::max<uint32_t>(khz, 1);
    Bytes request{DAP_SWJ_CLOCK};
    appendWord(request, m_speedKhz * 1000);
    expectOk(request, "set this speed");
    return m_speedKhz;
}

// Switches the pins of the probe on. Needed before the reset pin can be driven.
void CmsisDapProbe::connectPort() {
    if (m_portOpen) return;
    if (command({DAP_CONNECT, kPortSwd}, 2)[1] != kPortSwd) {
        throw ProbeError(ProbeError::Kind::Unsupported, "the CMSIS-DAP probe has no SWD");
    }
    m_portOpen = true;
    setSpeed(m_speedKhz);
    // No idle cycles, up to 100 repeats while the chip is busy, no value matching.
    expectOk({DAP_TRANSFER_CONFIGURE, 0, 100, 0, 0, 0}, "set up transfers");
    expectOk({DAP_SWD_CONFIGURE, 0}, "set up SWD");
}

void CmsisDapProbe::sendBits(const Bytes& bits, int count) {
    Bytes request{DAP_SWJ_SEQUENCE, uint8_t(count)};
    request.insert(request.end(), bits.begin(), bits.end());
    expectOk(request, "send the SWD start sequence");
}

void CmsisDapProbe::attach() {
    connectPort();
    m_select.reset();
    m_wordAccess = false;
    m_nextAddress.reset();

    // From the ARM Debug Interface specification: line reset, the code that switches a combined
    // JTAG/SWD port to SWD, line reset, idle. Then the ID has to be read first.
    const Bytes lineReset(7, 0xFF);
    sendBits(lineReset, 56);
    sendBits({0x9E, 0xE7}, 16);
    sendBits(lineReset, 56);
    sendBits({0x00}, 8);
    readDp(DP_IDCODE);

    writeDp(DP_ABORT, kClearErrors);
    writeDp(DP_SELECT, 0);
    writeDp(DP_CTRL_STAT, kPowerRequest);
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while ((readDp(DP_CTRL_STAT) & kPowerReady) != kPowerReady) {
        if (std::chrono::steady_clock::now() > end) {
            throw ProbeError(ProbeError::Kind::NoTarget, "the debug port of the chip cannot be powered up");
        }
    }
}

void CmsisDapProbe::detach() {
    if (!m_portOpen) return;
    m_portOpen = false;
    m_select.reset();
    m_wordAccess = false;
    command({DAP_DISCONNECT}, 2);
}

void CmsisDapProbe::setReset(bool asserted) {
    connectPort();
    // Drive the pin, then let the probe wait up to 1 ms for it to follow.
    Bytes request{DAP_SWJ_PINS, uint8_t(asserted ? 0 : kPinReset), kPinReset};
    appendWord(request, 1000);
    command(request, 2);
}

void CmsisDapProbe::checkAcknowledge(uint8_t answer) {
    const uint8_t acknowledge = answer & 0x07;
    if (acknowledge == 1 && (answer & 0x08) == 0) return;

    m_wordAccess = false;
    m_nextAddress.reset();
    if (acknowledge == 1) throw ProbeError(ProbeError::Kind::Protocol, "a transfer to the chip was damaged (parity error)");
    if (acknowledge == 2) {
        transfer(DP_ABORT, 0x01 | kClearErrors);  // give up the access that never ended
        throw ProbeError(ProbeError::Kind::Wait, "the chip stayed busy");
    }
    if (acknowledge == 4) {
        transfer(DP_ABORT, kClearErrors);  // otherwise every later access fails too
        throw ProbeError(ProbeError::Kind::Fault, "the chip refused the access");
    }
    m_select.reset();
    throw ProbeError(ProbeError::Kind::NoTarget, "the chip does not answer on SWD");
}

uint32_t CmsisDapProbe::transfer(uint8_t request, uint32_t value) {
    const std::vector<uint32_t> values = transferAll({{request, value}});
    return values.empty() ? 0 : values.front();
}

std::vector<uint32_t> CmsisDapProbe::transferAll(const std::vector<Access>& accesses) {
    Bytes packet{DAP_TRANSFER, 0, uint8_t(accesses.size())};
    size_t reads = 0;
    for (const Access& access : accesses) {
        packet.push_back(access.request);
        if (access.request & kRead) ++reads;
        else appendWord(packet, access.value);
    }
    const Bytes answer = command(packet, 3, 3 + 4 * reads);
    checkAcknowledge(answer[2]);  // of the last access that was tried
    if (answer[1] != accesses.size() || answer.size() < 3 + 4 * reads) {
        throw ProbeError(ProbeError::Kind::Protocol, "the CMSIS-DAP probe sent an unexpected answer");
    }
    std::vector<uint32_t> values(reads);
    for (size_t i = 0; i < reads; ++i) values[i] = wordAt(answer, 3 + 4 * i);
    return values;
}

uint32_t CmsisDapProbe::readDp(uint8_t address) {
    return transfer(uint8_t(kRead | (address & 0x0C)), 0);
}

void CmsisDapProbe::writeDp(uint8_t address, uint32_t value) {
    transfer(address & 0x0C, value);
    if (address == DP_SELECT) m_select = value;
}

void CmsisDapProbe::selectBank(uint8_t ap, uint8_t address) {
    const uint32_t wanted = uint32_t(ap) << 24 | (address & 0xF0u);
    if (m_select != wanted) writeDp(DP_SELECT, wanted);
}

uint32_t CmsisDapProbe::readAp(uint8_t ap, uint8_t address) {
    selectBank(ap, address);
    return transfer(uint8_t(kAccessPort | kRead | (address & 0x0C)), 0);
}

void CmsisDapProbe::writeAp(uint8_t ap, uint8_t address, uint32_t value) {
    if (ap == m_memoryPort.number) {
        m_nextAddress.reset();
        if (address == AP_CSW) m_wordAccess = false;
    }
    selectBank(ap, address);
    transfer(uint8_t(kAccessPort | (address & 0x0C)), value);
}

void CmsisDapProbe::useMemoryPort(const MemoryPort& port) {
    if (port == m_memoryPort) return;
    m_memoryPort = port;
    m_wordAccess = false;
    m_nextAddress.reset();
}

void CmsisDapProbe::prepareMemoryAccess() {
    if (!m_wordAccess) {
        m_security = 0;
        if (m_memoryPort.trustZone && (readAp(m_memoryPort.number, AP_CSW) & kSecureAllowed) == 0) m_security = kNotSecure;
        writeAp(m_memoryPort.number, AP_CSW, kWordAccess | m_security);
        m_wordAccess = true;
    }
    selectBank(m_memoryPort.number, AP_DRW);
}

// After a block the chip already points at the next word, except at the end of a window.
bool CmsisDapProbe::addressIsSet(uint32_t address) const {
    return m_nextAddress == address && address % kAddressWindow != 0;
}

void CmsisDapProbe::writeHalfword(uint32_t address, uint16_t value) {
    prepareMemoryAccess();  // finds out about m_security
    writeAp(m_memoryPort.number, AP_CSW, kHalfwordAccess | m_security);  // the next word access sets it back
    // The value travels on the half of the 32-bit bus that belongs to the address.
    transferAll({{uint8_t(kAccessPort | AP_TAR), address},
                 {uint8_t(kAccessPort | AP_DRW), uint32_t(value) << (8 * (address & 2))},
                 {uint8_t(kRead | DP_RDBUFF), 0}});
}

std::vector<uint32_t> CmsisDapProbe::accessWords(const std::vector<WordAccess>& accesses) {
    constexpr size_t kPerMessage = 5;  // 3 + 5 * (5 + 5) + 1 bytes fit into a packet of 64
    std::vector<uint32_t> values;
    if (accesses.empty()) return values;
    prepareMemoryAccess();
    for (size_t i = 0; i < accesses.size(); i += kPerMessage) {
        std::vector<Access> message;
        const size_t end = std::min(i + kPerMessage, accesses.size());
        for (size_t k = i; k < end; ++k) {
            message.push_back({uint8_t(kAccessPort | AP_TAR), accesses[k].address});
            if (accesses[k].write) message.push_back({uint8_t(kAccessPort | AP_DRW), accesses[k].value});
            else message.push_back({uint8_t(kAccessPort | kRead | AP_DRW), 0});
        }
        message.push_back({uint8_t(kRead | DP_RDBUFF), 0});  // shows whether the last write was refused
        m_nextAddress.reset();
        std::vector<uint32_t> part = transferAll(message);
        part.pop_back();
        values.insert(values.end(), part.begin(), part.end());
    }
    return values;
}

void CmsisDapProbe::readMemory(uint32_t address, uint32_t* words, size_t count) {
    while (count > 0) {
        const size_t part = std::min({count, size_t(kAddressWindow - address % kAddressWindow) / 4, (m_packetSize - 4) / 4});
        prepareMemoryAccess();
        if (part <= 8) {
            std::vector<Access> accesses;
            if (!addressIsSet(address)) accesses.push_back({uint8_t(kAccessPort | AP_TAR), address});
            accesses.insert(accesses.end(), part, {uint8_t(kAccessPort | kRead | AP_DRW), 0});
            const std::vector<uint32_t> values = transferAll(accesses);
            std::copy(values.begin(), values.end(), words);
            words += part;
            count -= part;
            address += uint32_t(4 * part);
            m_nextAddress = address;
            continue;
        }
        if (!addressIsSet(address)) writeAp(m_memoryPort.number, AP_TAR, address);
        const Bytes answer = command({DAP_TRANSFER_BLOCK, 0, uint8_t(part), uint8_t(part >> 8),
                                      uint8_t(kAccessPort | kRead | AP_DRW)}, 4, 4 + 4 * part);
        checkAcknowledge(answer[3]);
        if (size_t(answer[1] | answer[2] << 8) != part || answer.size() < 4 + 4 * part) {
            throw ProbeError(ProbeError::Kind::Protocol, "the CMSIS-DAP probe returned fewer words than asked for");
        }
        for (size_t i = 0; i < part; ++i) words[i] = wordAt(answer, 4 + 4 * i);
        words += part;
        count -= part;
        address += uint32_t(4 * part);
        m_nextAddress = address;
    }
}

void CmsisDapProbe::writeMemory(uint32_t address, const uint32_t* words, size_t count) {
    while (count > 0) {
        const size_t part = std::min({count, size_t(kAddressWindow - address % kAddressWindow) / 4, (m_packetSize - 5) / 4});
        prepareMemoryAccess();
        if (part <= 8) {
            std::vector<Access> accesses;
            if (!addressIsSet(address)) accesses.push_back({uint8_t(kAccessPort | AP_TAR), address});
            for (size_t i = 0; i < part; ++i) accesses.push_back({uint8_t(kAccessPort | AP_DRW), words[i]});
            accesses.push_back({uint8_t(kRead | DP_RDBUFF), 0});  // shows whether the last write was refused
            transferAll(accesses);
            words += part;
            count -= part;
            address += uint32_t(4 * part);
            m_nextAddress = address;
            continue;
        }
        if (!addressIsSet(address)) writeAp(m_memoryPort.number, AP_TAR, address);
        Bytes request{DAP_TRANSFER_BLOCK, 0, uint8_t(part), uint8_t(part >> 8), uint8_t(kAccessPort | AP_DRW)};
        for (size_t i = 0; i < part; ++i) appendWord(request, words[i]);
        const Bytes answer = command(request, 4);
        checkAcknowledge(answer[3]);
        if (size_t(answer[1] | answer[2] << 8) != part) {
            throw ProbeError(ProbeError::Kind::Protocol, "the CMSIS-DAP probe wrote fewer words than asked for");
        }
        // The chip reports a refused write only with the next access: ask before going on.
        readDp(DP_RDBUFF);
        words += part;
        count -= part;
        address += uint32_t(4 * part);
        m_nextAddress = address;
    }
}

}  // namespace native
