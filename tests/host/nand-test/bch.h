// Two binary BCH codecs over GF(2^14) that share the field only: the one of the engine model, and a slow one by definition
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <vector>

namespace bch {

// No source names the polynomial or the bit order of the JZ4780: x^14+x^10+x^6+x+1, the lowest bit of a byte first. The
// driver depends on neither.
struct Field {
    static constexpr uint32_t kM = 14u, kN = (1u << kM) - 1u, kPoly = 0x4443u;
    std::vector<uint16_t> exp, log;
    Field() : exp(2u * kN), log(kN + 1u) {
        uint32_t x = 1;
        for (uint32_t i = 0; i < kN; ++i) {
            exp[i] = exp[i + kN] = static_cast<uint16_t>(x);
            log[x] = static_cast<uint16_t>(i);
            x <<= 1;
            if (x > kN) x ^= kPoly;
        }
    }
    uint32_t mul(uint32_t a, uint32_t b) const { return a && b ? exp[log[a] + log[b]] : 0u; }
    uint32_t inv(uint32_t a) const { return exp[(kN - log[a]) % kN]; }
    uint32_t pow(uint64_t e) const { return exp[e % kN]; }
};
inline const Field& field() {
    static const Field f;
    return f;
}

inline bool bit(const uint8_t* p, uint32_t i) { return p[i / 8u] >> (i % 8u) & 1u; }

// Division by the generator, Berlekamp-Massey, Chien search
class Engine {
public:
    Engine(uint32_t t, uint32_t data) : _t(t), _data(data), _parity(Field::kM * t) {
        std::vector<uint32_t> g{1};
        std::vector<bool> seen(Field::kN);
        for (uint32_t i = 1; i < 2u * t; i += 2u) {
            if (seen[i]) continue;
            for (uint32_t c = i; !seen[c]; c = c * 2u % Field::kN) {
                seen[c] = true;
                g.push_back(0);
                for (size_t k = g.size() - 1u; k > 0; --k) g[k] = g[k - 1u] ^ field().mul(g[k], field().pow(c));
                g[0] = field().mul(g[0], field().pow(c));
            }
        }
        // the coefficient of x^(parity - 1) is bit 0 of the register, which moves down
        _gen.resize((_parity + 63u) / 64u);
        for (uint32_t k = 0; k < _parity; ++k) if (g[k]) _gen[(_parity - 1u - k) / 64u] |= uint64_t{1} << ((_parity - 1u - k) % 64u);
        _full = g.size() == _parity + 1u;
    }
    bool full() const { return _full; } // the parity has all its bits
    uint32_t parity_bytes() const { return (_parity + 7u) / 8u; }

    void encode(const uint8_t* data, uint8_t* parity) const {
        std::vector<uint64_t> r(_gen.size());
        for (uint32_t i = 0; i < _data * 8u; ++i) {
            const bool feedback = (r[0] & 1u) != bit(data, i);
            for (size_t w = 0; w < r.size(); ++w) r[w] = r[w] >> 1 | (w + 1u < r.size() ? r[w + 1u] << 63 : 0u);
            if (feedback) for (size_t w = 0; w < r.size(); ++w) r[w] ^= _gen[w];
        }
        for (uint32_t i = 0; i < parity_bytes(); ++i) parity[i] = static_cast<uint8_t>(r[i / 8u] >> (i % 8u * 8u));
    }

    // Positions of the wrong bits, counted from the first one of the data; false if there are too many
    bool decode(const uint8_t* data, const uint8_t* parity, std::vector<uint32_t>& wrong) const {
        wrong.clear();
        std::vector<uint8_t> diff(parity_bytes());
        encode(data, diff.data());
        bool clean = true;
        for (size_t i = 0; i < diff.size(); ++i) if (diff[i] ^= parity[i]) clean = false;
        if (clean) return true;
        std::vector<uint32_t> s(2u * _t + 1u);
        for (uint32_t i = 0; i < _parity; ++i)
            if (bit(diff.data(), i)) for (uint32_t j = 1; j <= 2u * _t; ++j) s[j] ^= field().pow(uint64_t{_parity - 1u - i} * j);
        std::vector<uint32_t> c{1}, b{1};
        uint32_t len = 0, gap = 1, last = 1;
        for (uint32_t n = 1; n <= 2u * _t; ++n) {
            uint32_t d = s[n];
            for (uint32_t i = 1; i <= len && i < c.size(); ++i) d ^= field().mul(c[i], s[n - i]);
            if (!d) { ++gap; continue; }
            const std::vector<uint32_t> before = c;
            const uint32_t f = field().mul(d, field().inv(last));
            if (c.size() < b.size() + gap) c.resize(b.size() + gap);
            for (size_t i = 0; i < b.size(); ++i) c[i + gap] ^= field().mul(f, b[i]);
            if (2u * len < n) len = n - len, b = before, last = d, gap = 1;
            else ++gap;
        }
        if (len > _t) return false;
        const uint32_t bits = _data * 8u + _parity;
        for (uint32_t at = 0; at < bits; ++at) {
            uint32_t v = 0;
            const uint64_t power = Field::kN - (bits - 1u - at) % Field::kN;
            for (size_t i = 0; i < c.size(); ++i) v ^= field().mul(c[i], field().pow(power * i));
            if (!v) wrong.push_back(at);
        }
        return wrong.size() == len;
    }

private:
    uint32_t _t, _data, _parity;
    bool _full = false;
    std::vector<uint64_t> _gen;
};

// The definition: a word is of the code if alpha^1 to alpha^2t are roots of it. Errors by the algorithm of Euclid.
class Reference {
public:
    Reference(uint32_t t, uint32_t data) : _t(t), _data(data), _parity(Field::kM * t) {}

    std::vector<uint32_t> syndromes(const uint8_t* data, const uint8_t* parity) const {
        std::vector<uint32_t> s(2u * _t);
        for (uint32_t j = 1; j <= 2u * _t; ++j) {
            uint32_t v = 0;
            const uint32_t root = field().pow(j);
            for (uint32_t i = 0; i < _data * 8u; ++i) v = field().mul(v, root) ^ bit(data, i);
            for (uint32_t i = 0; i < _parity; ++i) v = field().mul(v, root) ^ bit(parity, i);
            s[j - 1u] = v;
        }
        return s;
    }
    bool valid(const uint8_t* data, const uint8_t* parity) const {
        for (const uint32_t v : syndromes(data, parity)) if (v) return false;
        return true;
    }
    bool decode(const uint8_t* data, const uint8_t* parity, std::vector<uint32_t>& wrong) const {
        using Poly = std::vector<uint32_t>;
        const auto trim = [](Poly& p) { while (!p.empty() && !p.back()) p.pop_back(); };
        wrong.clear();
        Poly r0(2u * _t + 1u), r1 = syndromes(data, parity), v0, v1{1};
        r0.back() = 1;
        trim(r1);
        if (r1.empty()) return true;
        while (r1.size() > _t) { // until the degree is below t
            Poly q(r0.size() - r1.size() + 1u);
            while (r0.size() >= r1.size()) {
                const uint32_t f = field().mul(r0.back(), field().inv(r1.back()));
                const size_t shift = r0.size() - r1.size();
                q[shift] = f;
                for (size_t i = 0; i < r1.size(); ++i) r0[i + shift] ^= field().mul(f, r1[i]);
                trim(r0);
            }
            Poly v2(q.size() + v1.size());
            for (size_t i = 0; i < v0.size(); ++i) v2[i] = v0[i];
            for (size_t i = 0; i < q.size(); ++i) for (size_t k = 0; k < v1.size(); ++k) v2[i + k] ^= field().mul(q[i], v1[k]);
            trim(v2);
            r0.swap(r1), v0 = v1, v1 = v2;
            if (r1.empty()) break;
        }
        if (v1.empty() || v1.size() - 1u > _t || !v1[0]) return false;
        const uint32_t bits = _data * 8u + _parity;
        for (uint32_t at = 0; at < bits; ++at) {
            const uint32_t x = field().inv(field().pow(bits - 1u - at));
            uint32_t v = 0;
            for (size_t i = v1.size(); i-- > 0;) v = field().mul(v, x) ^ v1[i];
            if (!v) wrong.push_back(at);
        }
        return wrong.size() == v1.size() - 1u;
    }

private:
    uint32_t _t, _data, _parity;
};

} // namespace bch
