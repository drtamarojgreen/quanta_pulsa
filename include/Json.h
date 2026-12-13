#ifndef JSON_H
#define JSON_H

#include <cmath>
#include <cstdio>
#include <string>

// Minimal helpers for writing strict JSON (RFC 8259): every string is valid UTF-8 and
// every number is finite, so the output parses with any conforming parser.

// Quoted, escaped JSON string. Control characters become \uXXXX escapes and invalid
// UTF-8 sequences (e.g. raw bytes in file names) become U+FFFD.
inline std::string jsonString(const std::string& s) {
    std::string out = "\"";
    out.reserve(s.size() + 2);
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                default:
                    if (c < 0x20 || c == 0x7f) {
                        char buf[8];
                        std::snprintf(buf, sizeof buf, "\\u%04x", c);
                        out += buf;
                    } else {
                        out += static_cast<char>(c);
                    }
            }
            ++i;
            continue;
        }
        // Validate one multi-byte UTF-8 sequence (no overlongs, surrogates or > U+10FFFF).
        int len = (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        bool ok = len > 0 && i + len <= s.size();
        uint32_t cp = ok ? (c & (0xFF >> (len + 1))) : 0;
        for (int k = 1; ok && k < len; ++k) {
            unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) ok = false;
            else cp = (cp << 6) | (cc & 0x3F);
        }
        if (ok) {
            const uint32_t minimum[] = {0, 0, 0x80, 0x800, 0x10000};
            ok = cp >= minimum[len] && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF);
        }
        if (ok) {
            out.append(s, i, static_cast<size_t>(len));
            i += static_cast<size_t>(len);
        } else {
            out += "\xEF\xBF\xBD";  // U+FFFD replacement character
            ++i;
        }
    }
    out += '"';
    return out;
}

// JSON number with `decimals` places; null for NaN or infinity (which JSON cannot express).
inline std::string jsonNumber(double v, int decimals = 4) {
    if (!std::isfinite(v)) return "null";
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", decimals, v);
    return buf;
}

inline const char* jsonBool(bool b) { return b ? "true" : "false"; }

#endif // JSON_H
