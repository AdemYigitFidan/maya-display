#include "core/hello_caps.hpp"

#include <algorithm>
#include <cstring>

#include "maya_proto_codec.hpp"

namespace maya::client {
namespace {

class Parser {
  public:
    explicit Parser(std::string_view s) : s_(s) {}

    bool parse(HelloCaps &out) {
        HelloCaps c;
        unsigned seen = 0;
        enum : unsigned { kApi = 1, kW = 2, kH = 4, kPpi = 8, kRefresh = 16, kCodecs = 32, kDec = 64 };
        if (!expect('{'))
            return false;
        ws();
        if (peek() == '}')
            return false;
        for (;;) {
            std::string key;
            if (!string(key) || !expect(':'))
                return false;
            uint64_t n = 0;
            if (key == "android_api") {
                if (!number(n))
                    return false;
                c.android_api = static_cast<uint16_t>(n);
                seen |= kApi;
            } else if (key == "panel_w") {
                if (!number(n))
                    return false;
                c.panel_w = static_cast<uint16_t>(n);
                seen |= kW;
            } else if (key == "panel_h") {
                if (!number(n))
                    return false;
                c.panel_h = static_cast<uint16_t>(n);
                seen |= kH;
            } else if (key == "panel_ppi_x10") {
                if (!number(n))
                    return false;
                c.panel_ppi_x10 = static_cast<uint16_t>(n);
                seen |= kPpi;
            } else if (key == "refresh_x100") {
                if (!refresh(c))
                    return false;
                seen |= kRefresh;
            } else if (key == "codecs") {
                if (!codecs(c))
                    return false;
                seen |= kCodecs;
            } else if (key == "decoder") {
                if (!string(c.decoder))
                    return false;
                seen |= kDec;
            } else if (key == "decoder_fallback") {
                if (!string(c.decoder_fallback))
                    return false;
            } else if (!skip_value()) {
                return false;
            }
            ws();
            if (peek() == ',') {
                ++i_;
                continue;
            }
            if (!expect('}'))
                return false;
            break;
        }
        if (seen != 127u)
            return false;
        out = std::move(c);
        return true;
    }

  private:
    char peek() const { return i_ < s_.size() ? s_[i_] : '\0'; }
    void ws() {
        while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r'))
            ++i_;
    }
    bool expect(char ch) {
        ws();
        if (peek() != ch)
            return false;
        ++i_;
        return true;
    }
    bool string(std::string &out) {
        ws();
        if (peek() != '"')
            return false;
        ++i_;
        out.clear();
        while (i_ < s_.size()) {
            char ch = s_[i_++];
            if (ch == '"')
                return true;
            if (ch == '\\') {
                if (i_ >= s_.size())
                    return false;
                char e = s_[i_++];
                switch (e) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case '"': case '\\': case '/': out.push_back(e); break;
                case 'u':
                    if (i_ + 4 > s_.size())
                        return false;
                    i_ += 4;
                    out.push_back('?');
                    break;
                default: return false;
                }
            } else {
                out.push_back(ch);
            }
        }
        return false; // unterminated
    }
    // Non-negative integer; a fraction/exponent is consumed and ignored.
    bool number(uint64_t &out) {
        ws();
        size_t start = i_;
        out = 0;
        while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') {
            if (out < (UINT64_MAX / 10) - 10)
                out = out * 10 + static_cast<uint64_t>(s_[i_] - '0');
            ++i_;
        }
        if (i_ == start)
            return false;
        if (peek() == '.' || peek() == 'e' || peek() == 'E') {
            while (i_ < s_.size() && std::strchr("0123456789.eE+-", s_[i_]) != nullptr)
                ++i_;
        }
        return true;
    }
    bool refresh(HelloCaps &c) {
        if (!expect('['))
            return false;
        ws();
        if (peek() == ']') {
            ++i_;
            return true;
        }
        for (;;) {
            uint64_t n;
            if (!number(n))
                return false;
            if (c.n_refresh < c.refresh_x100.size())
                c.refresh_x100[c.n_refresh++] = static_cast<uint16_t>(n);
            ws();
            if (peek() == ',') {
                ++i_;
                continue;
            }
            return expect(']');
        }
    }
    bool codecs(HelloCaps &c) {
        if (!expect('['))
            return false;
        ws();
        if (peek() == ']') {
            ++i_;
            return true;
        }
        for (;;) {
            MayaCodecCap cap{};
            if (!codec(cap))
                return false;
            if (c.n_codecs < c.codecs.size())
                c.codecs[c.n_codecs++] = cap;
            ws();
            if (peek() == ',') {
                ++i_;
                continue;
            }
            return expect(']');
        }
    }
    bool codec(MayaCodecCap &cap) {
        if (!expect('{'))
            return false;
        ws();
        if (peek() == '}') {
            ++i_;
            return false;
        }
        bool have_fourcc = false;
        for (;;) {
            std::string key;
            if (!string(key) || !expect(':'))
                return false;
            uint64_t n;
            if (key == "fourcc") {
                std::string f;
                if (!string(f) || f.size() != 4)
                    return false;
                cap.fourcc = MAYA_FOURCC(f[0], f[1], f[2], f[3]);
                have_fourcc = true;
            } else if (key == "max_w") {
                if (!number(n))
                    return false;
                cap.max_w = static_cast<uint16_t>(n);
            } else if (key == "max_h") {
                if (!number(n))
                    return false;
                cap.max_h = static_cast<uint16_t>(n);
            } else if (key == "flags") {
                if (!number(n))
                    return false;
                cap.flags = static_cast<uint32_t>(n);
            } else if (!skip_value()) {
                return false;
            }
            ws();
            if (peek() == ',') {
                ++i_;
                continue;
            }
            return expect('}') && have_fourcc;
        }
    }
    bool skip_value(int depth = 0) {
        if (depth > 16)
            return false;
        ws();
        char ch = peek();
        if (ch == '"') {
            std::string tmp;
            return string(tmp);
        }
        if (ch == '{' || ch == '[') {
            char close = ch == '{' ? '}' : ']';
            ++i_;
            ws();
            if (peek() == close) {
                ++i_;
                return true;
            }
            for (;;) {
                if (ch == '{') {
                    std::string k;
                    if (!string(k) || !expect(':'))
                        return false;
                }
                if (!skip_value(depth + 1))
                    return false;
                ws();
                if (peek() == ',') {
                    ++i_;
                    continue;
                }
                return expect(close);
            }
        }
        // literal or number: consume until delimiter
        size_t start = i_;
        while (i_ < s_.size() && std::strchr(",}] \t\r\n", s_[i_]) == nullptr)
            ++i_;
        return i_ > start;
    }

    std::string_view s_;
    size_t i_ = 0;
};

} // namespace

bool parse_hello_caps(std::string_view json, HelloCaps &out) {
    Parser p(json);
    return p.parse(out);
}

MayaHello build_hello(const HelloCaps &caps) noexcept {
    MayaHello h{};
    h.proto_version = MAYA_PROTO_VERSION;
    h.android_api = caps.android_api;
    h.panel_w = caps.panel_w;
    h.panel_h = caps.panel_h;
    h.panel_ppi_x10 = caps.panel_ppi_x10;
    h.n_refresh = static_cast<uint8_t>(std::min<size_t>(caps.n_refresh, MAYA_MAX_REFRESH));
    h.n_codecs = static_cast<uint8_t>(std::min<size_t>(caps.n_codecs, MAYA_MAX_CODECS));
    for (uint8_t i = 0; i < h.n_refresh; ++i)
        h.refresh_rates_x100[i] = caps.refresh_x100[i];
    for (uint8_t i = 0; i < h.n_codecs; ++i)
        h.codecs[i] = caps.codecs[i];
    size_t n = std::min<size_t>(caps.decoder.size(), MAYA_DECODER_NAME_LEN - 1);
    std::memcpy(h.decoder_name, caps.decoder.data(), n);
    return h;
}

MayaPong make_pong(const MayaPing &ping, uint64_t t1, uint64_t t2) noexcept {
    MayaPong p{};
    p.t0_host_us = ping.t0_host_us;
    p.t1_client_rx_us = t1;
    p.t2_client_tx_us = t2;
    return p;
}

bool validate_cursor_shape(std::span<const uint8_t> payload) noexcept {
    MayaCursorShape s;
    if (!proto::read_payload(payload, s))
        return false;
    if (s.w < 1 || s.w > 256 || s.h < 1 || s.h > 256)
        return false;
    return payload.size() == sizeof(MayaCursorShape) + static_cast<size_t>(s.w) * s.h * 4;
}

} // namespace maya::client
