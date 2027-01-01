// USB access on Windows through WinUSB and the HID driver, which are part of the system. ST's own
// ST-Link driver and CMSIS-DAP v2 probes use WinUSB, CMSIS-DAP v1 probes are HID devices, so nothing
// has to be installed.
#include "UsbPipe.h"
#include "DebugProbe.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <winusb.h>
extern "C" {  // the header of MinGW does not say this itself
#include <hidsdi.h>
}

#include <algorithm>
#include <cwchar>

namespace native {
namespace {

constexpr ULONG kTimeoutMs = 3000;
constexpr ULONG kDrainTimeoutMs = 20;

std::string toUtf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring toWide(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring out(size_t(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), size);
    return out;
}

std::wstring upper(std::wstring text) {
    std::transform(text.begin(), text.end(), text.begin(), [](wchar_t c) { return wchar_t(towupper(c)); });
    return text;
}

[[noreturn]] void usbError(const std::string& what) {
    const DWORD code = GetLastError();
    std::string text = what + " (Windows error " + std::to_string(code) + ")";
    if (code == ERROR_ACCESS_DENIED || code == ERROR_SHARING_VIOLATION) text += ": another program is using the probe";
    if (code == ERROR_SEM_TIMEOUT) text += ": the probe did not answer in time";
    throw ProbeError(ProbeError::Kind::Usb, text);
}

// Closes a SetupAPI device list when it goes out of scope.
struct DeviceList {
    HDEVINFO handle;
    explicit DeviceList(HDEVINFO h) : handle(h) {}
    ~DeviceList() { if (handle != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(handle); }
    DeviceList(const DeviceList&) = delete;
    DeviceList& operator=(const DeviceList&) = delete;
    bool valid() const { return handle != INVALID_HANDLE_VALUE; }
};

std::wstring stringProperty(HDEVINFO list, SP_DEVINFO_DATA& device, DWORD property) {
    wchar_t buffer[512] = {};
    if (!SetupDiGetDeviceRegistryPropertyW(list, &device, property, nullptr, reinterpret_cast<BYTE*>(buffer),
                                           sizeof(buffer) - sizeof(wchar_t), nullptr)) return {};
    return buffer;
}

// The name in the USB descriptor. The "friendly name" may be a generic text of the driver.
std::wstring reportedName(HDEVINFO list, SP_DEVINFO_DATA& device) {
    // DEVPKEY_Device_BusReportedDeviceDesc
    static const DEVPROPKEY key = {{0x540b947e, 0x8b40, 0x45bc, {0xa8, 0xa2, 0x6a, 0x0b, 0x89, 0x4c, 0xbd, 0xa2}}, 4};
    wchar_t buffer[512] = {};
    DEVPROPTYPE type = 0;
    if (!SetupDiGetDevicePropertyW(list, &device, &key, &type, reinterpret_cast<BYTE*>(buffer),
                                   sizeof(buffer) - sizeof(wchar_t), nullptr, 0)) return {};
    return buffer;
}

// The interface GUID a WinUSB device registered; it leads to the path that can be opened.
std::wstring interfaceGuid(HDEVINFO list, SP_DEVINFO_DATA& device) {
    HKEY key = SetupDiOpenDevRegKey(list, &device, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE) return {};
    std::wstring result;
    for (const wchar_t* name : {L"DeviceInterfaceGUIDs", L"DeviceInterfaceGUID"}) {
        wchar_t buffer[256] = {};
        DWORD size = sizeof(buffer) - 2 * sizeof(wchar_t);
        if (RegQueryValueExW(key, name, nullptr, nullptr, reinterpret_cast<BYTE*>(buffer), &size) == ERROR_SUCCESS) {
            result = buffer;  // the first one of a list
            if (!result.empty()) break;
        }
    }
    RegCloseKey(key);
    return result;
}

std::wstring devicePath(const GUID& guid, const std::wstring& instanceId) {
    DeviceList list(SetupDiGetClassDevsW(&guid, instanceId.c_str(), nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE));
    if (!list.valid()) return {};
    SP_DEVICE_INTERFACE_DATA item = {};
    item.cbSize = sizeof(item);
    if (!SetupDiEnumDeviceInterfaces(list.handle, nullptr, &guid, 0, &item)) return {};
    DWORD size = 0;
    SetupDiGetDeviceInterfaceDetailW(list.handle, &item, nullptr, 0, &size, nullptr);
    if (size == 0) return {};
    std::vector<BYTE> buffer(size);
    auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
    detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
    if (!SetupDiGetDeviceInterfaceDetailW(list.handle, &item, detail, size, nullptr, nullptr)) return {};
    return detail->DevicePath;
}

std::wstring winUsbPath(HDEVINFO list, SP_DEVINFO_DATA& device, const std::wstring& instanceId) {
    GUID guid;
    if (CLSIDFromString(interfaceGuid(list, device).c_str(), &guid) != NOERROR) return {};
    return devicePath(guid, instanceId);
}

// Windows puts a second device on top of a HID interface; that one can be opened.
std::wstring hidPath(const SP_DEVINFO_DATA& device) {
    DEVINST child = 0;
    wchar_t id[MAX_DEVICE_ID_LEN + 1] = {};
    if (CM_Get_Child(&child, device.DevInst, 0) != CR_SUCCESS
        || CM_Get_Device_IDW(child, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) return {};
    GUID guid;
    HidD_GetHidGuid(&guid);
    return devicePath(guid, id);
}

// "USB\VID_0483&PID_374B\066BFF..." -> the last part. Windows makes up a text with '&' in it
// when the device has no serial number.
std::string serialFromInstance(const std::wstring& instanceId) {
    const size_t slash = instanceId.rfind(L'\\');
    if (slash == std::wstring::npos) return {};
    const std::wstring last = instanceId.substr(slash + 1);
    return last.find(L'&') == std::wstring::npos ? toUtf8(last) : std::string();
}

class WinUsbPipe : public UsbPipe {
public:
    explicit WinUsbPipe(const std::wstring& path) {
        m_file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
        if (m_file == INVALID_HANDLE_VALUE) usbError("cannot open the probe");
        if (!WinUsb_Initialize(m_file, &m_usb)) {
            const DWORD code = GetLastError();
            CloseHandle(m_file);
            SetLastError(code);
            usbError("cannot use the probe");
        }
        if (!findEndpoints()) {
            close();
            throw ProbeError(ProbeError::Kind::Usb, "the probe has no usable USB endpoints");
        }
        // A program that was killed in the middle of a command leaves its answer behind.
        setTimeout(m_in, kDrainTimeoutMs);
        uint8_t rest[1024];
        ULONG got = 0;
        for (int i = 0; i < 16 && WinUsb_ReadPipe(m_usb, m_in, rest, sizeof(rest), &got, nullptr); ++i) {}
        setTimeout(m_in, kTimeoutMs);
        setTimeout(m_out, kTimeoutMs);
    }

    ~WinUsbPipe() override { close(); }
    WinUsbPipe(const WinUsbPipe&) = delete;
    WinUsbPipe& operator=(const WinUsbPipe&) = delete;

    void write(const uint8_t* data, size_t size) override {
        ULONG done = 0;
        if (!WinUsb_WritePipe(m_usb, m_out, const_cast<uint8_t*>(data), ULONG(size), &done, nullptr)) {
            usbError("sending to the probe failed");
        }
        if (done != size) throw ProbeError(ProbeError::Kind::Usb, "the probe took only a part of the data");
    }

    size_t read(uint8_t* data, size_t size) override {
        ULONG done = 0;
        if (!WinUsb_ReadPipe(m_usb, m_in, data, ULONG(size), &done, nullptr)) usbError("reading from the probe failed");
        return done;
    }

private:
    // The first bulk endpoint of each direction carries the commands; a second IN endpoint is SWO.
    bool findEndpoints() {
        USB_INTERFACE_DESCRIPTOR interface_ = {};
        if (!WinUsb_QueryInterfaceSettings(m_usb, 0, &interface_)) return false;
        for (UCHAR i = 0; i < interface_.bNumEndpoints; ++i) {
            WINUSB_PIPE_INFORMATION pipe = {};
            if (!WinUsb_QueryPipe(m_usb, 0, i, &pipe) || pipe.PipeType != UsbdPipeTypeBulk) continue;
            UCHAR& slot = (pipe.PipeId & 0x80) ? m_in : m_out;
            if (slot == 0) slot = pipe.PipeId;
        }
        return m_in != 0 && m_out != 0;
    }

    void setTimeout(UCHAR pipe, ULONG milliseconds) {
        WinUsb_SetPipePolicy(m_usb, pipe, PIPE_TRANSFER_TIMEOUT, sizeof(milliseconds), &milliseconds);
    }

    void close() {
        WinUsb_Free(m_usb);
        CloseHandle(m_file);
    }

    HANDLE m_file = INVALID_HANDLE_VALUE;
    WINUSB_INTERFACE_HANDLE m_usb = nullptr;
    UCHAR m_in = 0;
    UCHAR m_out = 0;
};

// CMSIS-DAP v1: every message is one HID report of a fixed size. Windows puts the number of the
// report in front of it, which is 0 because these probes have only one.
class HidPipe : public UsbPipe {
public:
    explicit HidPipe(const std::wstring& path) {
        m_file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (m_file == INVALID_HANDLE_VALUE) usbError("cannot open the probe");
        m_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        PHIDP_PREPARSED_DATA description = nullptr;
        HIDP_CAPS sizes = {};
        if (HidD_GetPreparsedData(m_file, &description)) {
            HidP_GetCaps(description, &sizes);
            HidD_FreePreparsedData(description);
        }
        if (!m_event || sizes.InputReportByteLength < 2 || sizes.OutputReportByteLength < 2) {
            close();
            throw ProbeError(ProbeError::Kind::Usb, "the probe has no usable HID reports");
        }
        m_input.resize(sizes.InputReportByteLength);
        m_output.resize(sizes.OutputReportByteLength);
        HidD_FlushQueue(m_file);  // answers meant for a program that was killed
    }

    ~HidPipe() override { close(); }
    HidPipe(const HidPipe&) = delete;
    HidPipe& operator=(const HidPipe&) = delete;

    size_t largestMessage() const override { return std::min(m_input.size(), m_output.size()) - 1; }

    void write(const uint8_t* data, size_t size) override {
        if (size > m_output.size() - 1) throw ProbeError(ProbeError::Kind::Usb, "the message is too long for the probe");
        std::fill(m_output.begin(), m_output.end(), uint8_t(0));
        std::copy(data, data + size, m_output.begin() + 1);
        OVERLAPPED state = {};
        state.hEvent = m_event;
        finish(WriteFile(m_file, m_output.data(), DWORD(m_output.size()), nullptr, &state), state, "sending to the probe failed");
    }

    // The report is always complete; what follows the answer in it is padding.
    size_t read(uint8_t* data, size_t size) override {
        OVERLAPPED state = {};
        state.hEvent = m_event;
        const size_t got = finish(ReadFile(m_file, m_input.data(), DWORD(m_input.size()), nullptr, &state), state,
                                  "reading from the probe failed");
        const size_t count = std::min(size, got > 0 ? got - 1 : 0);
        std::copy_n(m_input.begin() + 1, count, data);
        return count;
    }

private:
    size_t finish(BOOL done, OVERLAPPED& state, const char* what) {
        DWORD count = 0;
        if (!done && GetLastError() != ERROR_IO_PENDING) usbError(what);
        if (GetOverlappedResultEx(m_file, &state, &count, kTimeoutMs, FALSE)) return count;
        const DWORD code = GetLastError();
        // Windows must not write into our buffers any more once this function is left.
        CancelIoEx(m_file, &state);
        GetOverlappedResult(m_file, &state, &count, TRUE);
        SetLastError(code == WAIT_TIMEOUT ? ERROR_SEM_TIMEOUT : code);
        usbError(what);
    }

    void close() {
        if (m_event) CloseHandle(m_event);
        CloseHandle(m_file);
    }

    HANDLE m_file = INVALID_HANDLE_VALUE;
    HANDLE m_event = nullptr;
    std::vector<uint8_t> m_input;
    std::vector<uint8_t> m_output;
};

}  // namespace

std::vector<ProbeDescription> listAttachedProbes() {
    std::vector<ProbeDescription> probes;
    DeviceList list(SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES));
    if (!list.valid()) return probes;

    SP_DEVINFO_DATA device = {};
    device.cbSize = sizeof(device);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(list.handle, i, &device); ++i) {
        wchar_t idBuffer[MAX_DEVICE_ID_LEN + 1] = {};
        if (!SetupDiGetDeviceInstanceIdW(list.handle, &device, idBuffer, MAX_DEVICE_ID_LEN, nullptr)) continue;
        const std::wstring instanceId = idBuffer;
        unsigned vid = 0, pid = 0;
        if (swscanf(upper(instanceId).c_str(), L"USB\\VID_%4x&PID_%4x", &vid, &pid) != 2) continue;

        ProbeDescription probe;
        probe.vendorId = uint16_t(vid);
        probe.productId = uint16_t(pid);
        const std::wstring driver = upper(stringProperty(list.handle, device, SPDRP_SERVICE));
        probe.driver = toUtf8(driver);
        std::wstring name = reportedName(list.handle, device);
        if (name.empty()) name = stringProperty(list.handle, device, SPDRP_DEVICEDESC);
        if (isStLink(probe.vendorId, probe.productId)) {
            probe.family = ProbeFamily::StLink;
        } else if (vid == 0x1366) {
            probe.family = ProbeFamily::JLink;
        } else if (upper(name).find(L"CMSIS-DAP") != std::wstring::npos) {
            // The CMSIS-DAP standard asks for this text in the name of the interface.
            probe.family = ProbeFamily::CmsisDap;
        } else {
            continue;
        }
        probe.name = toUtf8(name);
        probe.hid = probe.family == ProbeFamily::CmsisDap && driver == L"HIDUSB";
        if (driver == L"WINUSB" && probe.family != ProbeFamily::JLink) {
            probe.path = toUtf8(winUsbPath(list.handle, device, instanceId));
        } else if (probe.hid) {
            probe.path = toUtf8(hidPath(device));
        }

        // A part of a composite device has no serial number of its own: ask the parent.
        probe.serial = serialFromInstance(instanceId);
        DEVINST parent = 0;
        if (instanceId.find(L"&MI_") != std::wstring::npos && CM_Get_Parent(&parent, device.DevInst, 0) == CR_SUCCESS
            && CM_Get_Device_IDW(parent, idBuffer, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS) {
            probe.serial = serialFromInstance(idBuffer);
            // The name of the whole device ("ColdHex Link") says more than that of the interface.
            DeviceList whole(SetupDiCreateDeviceInfoList(nullptr, nullptr));
            SP_DEVINFO_DATA parentData = {};
            parentData.cbSize = sizeof(parentData);
            if (whole.valid() && SetupDiOpenDeviceInfoW(whole.handle, idBuffer, nullptr, 0, &parentData)) {
                const std::wstring parentName = reportedName(whole.handle, parentData);
                if (!parentName.empty()) probe.name = toUtf8(parentName);
            }
        }

        // The device and each of its interfaces show up here. Keep one entry for each probe: the
        // first that can be used, otherwise the one that tells most about the driver. Many probes
        // offer both versions of CMSIS-DAP; v2 is the faster one.
        const auto known = std::find_if(probes.begin(), probes.end(), [&](const ProbeDescription& p) {
            return p.vendorId == probe.vendorId && p.productId == probe.productId && p.serial == probe.serial;
        });
        if (known == probes.end()) probes.push_back(probe);
        else if (known->hid && !probe.hid && !probe.path.empty()) *known = probe;
        else if (known->path.empty() && (!probe.path.empty() || known->driver.empty() || known->driver == "USBCCGP")) *known = probe;
    }
    return probes;
}

std::unique_ptr<UsbPipe> openUsbPipe(const ProbeDescription& probe) {
    if (probe.hid) return std::make_unique<HidPipe>(toWide(probe.path));
    return std::make_unique<WinUsbPipe>(toWide(probe.path));
}

}  // namespace native
