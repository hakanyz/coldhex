#pragma once

#include <QList>
#include <QPair>
#include <QString>

// A value of a YAML file, as far as chip descriptions use YAML: nested lists and maps written with
// indentation, plain or quoted texts, and tags such as !Nvm. No anchors, no "flow" style except [].
class YamlNode {
public:
    // On failure the result is empty and `error` names the line.
    static YamlNode parse(const QString& text, QString* error = nullptr);

    QString tag;    // without the '!'
    QString text;   // for a plain value
    QList<QPair<QString, YamlNode>> map;
    QList<YamlNode> list;

    bool isEmpty() const { return tag.isEmpty() && text.isEmpty() && map.isEmpty() && list.isEmpty(); }
    // The value of a key; an empty node when the key is missing.
    const YamlNode& operator[](const char* key) const;
    // Numbers may be written as 123 or 0x7B.
    quint64 number(quint64 fallback = 0) const;
    bool boolean(bool fallback) const;
    bool isNumber() const;
};
