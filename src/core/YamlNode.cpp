#include "YamlNode.h"
#include <QStringList>

namespace {

struct Line {
    int number = 0;
    int indent = 0;
    QString text;
};

struct ParseError {
    int line;
    QString what;
};

constexpr int kMaximumDepth = 40;

class Parser {
public:
    explicit Parser(const QString& text) {
        int number = 0;
        for (const QString& raw : text.split('\n')) {
            ++number;
            int indent = 0;
            while (indent < raw.size() && raw[indent] == ' ') ++indent;
            const QString content = raw.mid(indent).trimmed();
            if (content.isEmpty() || content.startsWith('#') || content == "---") continue;
            m_lines.append({number, indent, content});
        }
    }

    YamlNode run() {
        if (m_lines.isEmpty()) return {};
        const YamlNode node = block(m_lines.first().indent, 0);
        if (m_at < m_lines.size()) fail("wrong indentation");
        return node;
    }

private:
    [[noreturn]] void fail(const QString& what) const {
        throw ParseError{m_at < m_lines.size() ? m_lines[m_at].number : -1, what};
    }
    bool more() const { return m_at < m_lines.size(); }
    static bool isItem(const QString& text) { return text == "-" || text.startsWith("- "); }

    // Where the key ends: at a colon that is followed by a space or the end of the line.
    static int keyEnd(const QString& text) {
        for (int i = 0; i < text.size(); ++i) {
            if (text[i] == ':' && (i + 1 == text.size() || text[i + 1] == ' ')) return i;
        }
        return -1;
    }

    static QString plain(QString text) {
        text = text.trimmed();
        if (text.size() >= 2 && (text[0] == '\'' || text[0] == '"')) {
            const int end = int(text.indexOf(text[0], 1));
            if (end > 0) return text.mid(1, end - 1);
        }
        const int comment = int(text.indexOf(" #"));
        return comment >= 0 ? text.left(comment).trimmed() : text;
    }

    YamlNode block(int indent, int depth) {
        if (depth > kMaximumDepth) fail("too many levels");
        return isItem(m_lines[m_at].text) ? sequence(indent, depth) : mapping(indent, depth);
    }

    YamlNode sequence(int indent, int depth) {
        YamlNode node;
        while (more() && m_lines[m_at].indent == indent && isItem(m_lines[m_at].text)) {
            Line& line = m_lines[m_at];
            QString rest = line.text.mid(1);
            int offset = 1;
            for (const QChar c : rest) {
                if (c != ' ') break;
                ++offset;
            }
            rest = rest.trimmed();
            YamlNode item;
            if (rest.startsWith('!')) {
                item = value(rest, indent, depth, false);
            } else if (keyEnd(rest) >= 0 && rest[0] != '"' && rest[0] != '\'') {
                // "- name: X" starts a map whose keys stand where "name" stands.
                line.indent = indent + offset;
                line.text = rest;
                item = mapping(line.indent, depth + 1);
            } else {
                item = value(rest, indent, depth, false);
            }
            node.list.append(item);
        }
        return node;
    }

    YamlNode mapping(int indent, int depth) {
        if (depth > kMaximumDepth) fail("too many levels");
        YamlNode node;
        while (more() && m_lines[m_at].indent == indent && !isItem(m_lines[m_at].text)) {
            const QString text = m_lines[m_at].text;
            const int end = keyEnd(text);
            if (end < 0) fail("a key with ':' is expected");
            node.map.append({plain(text.left(end)), value(text.mid(end + 1).trimmed(), indent, depth, true)});
        }
        return node;
    }

    // What follows a key or a dash. Moves past the current line and everything that belongs to it.
    YamlNode value(QString text, int indent, int depth, bool afterKey) {
        ++m_at;
        QString tag;
        if (text.startsWith('!')) {
            tag = text.section(' ', 0, 0).mid(1);
            text = text.section(' ', 1).trimmed();
        }
        if (text.startsWith('#')) text.clear();
        YamlNode node;
        if (text == ">" || text == "|" || text == ">-" || text == "|-") {
            QStringList parts;
            for (; more() && m_lines[m_at].indent > indent; ++m_at) parts.append(m_lines[m_at].text);
            node.text = parts.join(text.startsWith('>') ? ' ' : '\n');
        } else if (text == "[]" || text == "{}" || text == "~" || text == "null") {
            // stays empty
        } else if (!text.isEmpty()) {
            node.text = plain(text);
        } else if (more()) {
            const Line& next = m_lines[m_at];
            // A list may stand at the same indentation as its key.
            if (next.indent > indent || (afterKey && next.indent == indent && isItem(next.text))) node = block(next.indent, depth + 1);
        }
        node.tag = tag;
        return node;
    }

    QList<Line> m_lines;
    int m_at = 0;
};

}  // namespace

YamlNode YamlNode::parse(const QString& text, QString* error) {
    try {
        return Parser(text).run();
    } catch (const ParseError& e) {
        if (error) *error = e.line > 0 ? QString("line %1: %2").arg(e.line).arg(e.what) : e.what;
        return {};
    }
}

const YamlNode& YamlNode::operator[](const char* key) const {
    static const YamlNode missing;
    for (const auto& entry : map) {
        if (entry.first == QLatin1String(key)) return entry.second;
    }
    return missing;
}

quint64 YamlNode::number(quint64 fallback) const {
    bool ok = false;
    const quint64 value = text.toULongLong(&ok, 0);
    return ok ? value : fallback;
}

bool YamlNode::isNumber() const {
    bool ok = false;
    text.toULongLong(&ok, 0);
    return ok;
}

bool YamlNode::boolean(bool fallback) const {
    if (text == "true") return true;
    if (text == "false") return false;
    return fallback;
}
