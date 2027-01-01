#pragma once

#include "native/DebugProbe.h"
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

// A J-Link as a probe for ColdHex's own C++ code (src/native), so that the same recipes, such as
// Lock and Unlock, work with it. Every read starts SEGGER's J-Link Commander once; writes are
// collected and sent with the next read, in order. That is slow (about half a second for each
// read), but enough for a handful of registers.
//
// The Commander gets the name of the core and never that of the chip: with a chip name it removes
// the read-out protection by itself while it connects, which erases the flash.
//
// Blocks while the Commander runs: for worker threads only.
class JLinkProbe : public native::DebugProbe {
public:
    // `arguments` is the command line without the script file.
    JLinkProbe(const QString& commander, const QStringList& arguments);
    ~JLinkProbe() override;

    std::string name() const override { return "J-Link"; }
    std::string firmware() const override { return {}; }
    std::optional<double> targetVoltage() override { return std::nullopt; }
    uint32_t setSpeed(uint32_t khz) override { return khz; }  // part of the command line
    void attach() override {}
    void detach() override { flush(); }
    void setReset(bool) override { unsupported(); }

    uint32_t readDp(uint8_t) override { unsupported(); }
    void writeDp(uint8_t, uint32_t) override { unsupported(); }
    uint32_t readAp(uint8_t, uint8_t) override { unsupported(); }
    void writeAp(uint8_t, uint8_t, uint32_t) override { unsupported(); }

    void readMemory(uint32_t address, uint32_t* words, size_t count) override;
    void writeMemory(uint32_t address, const uint32_t* words, size_t count) override;
    void writeHalfword(uint32_t address, uint16_t value) override;

    // Sends what is still waiting.
    void flush();
    void resetAndRun();

    // The words of "08000000 = 20020000 080360ED" lines in the output of the Commander.
    static QList<quint32> wordsIn(const QString& output);

private:
    [[noreturn]] static void unsupported();
    QString execute(const QStringList& commands);

    QString m_commander;
    QStringList m_arguments;
    QStringList m_waiting;
    QTemporaryDir m_folder;
};
