#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include <random>
#include <algorithm>

static inline bool buildFreqs(const uint8_t* counts, uint32_t K, uint32_t totalCount,
        uint32_t scaleBits, uint16_t* freq, uint16_t* cum) {
    const uint32_t M = 1u << scaleBits;
    if (K == 0 || K > 127 || M < K) return false;
    if (K == 1) { freq[0] = (uint16_t)M; cum[0] = 0; return true; }
    uint32_t sum = 0;
    for (uint32_t s = 0; s < K; ++s) {
        if (counts[s] == 0) return false;
        sum += counts[s];
        freq[s] = 1;
    }
    if (sum != totalCount) return false;
    const uint32_t rem = M - K;
    uint32_t used = 0;
    for (uint32_t s = 0; s < K; ++s) {
        const uint32_t add = (uint32_t)(((uint64_t)counts[s] * (uint64_t)rem) / (uint64_t)sum);
        freq[s] = (uint16_t)(freq[s] + add);
        used += add;
    }
    uint32_t extra = rem - used;
    for (uint32_t s = 0; s < K && extra > 0; ++s) { freq[s]++; --extra; }
    if (extra) return false;
    uint32_t acc = 0;
    for (uint32_t s = 0; s < K; ++s) {
        cum[s] = (uint16_t)acc;
        acc += freq[s];
    }
    return acc == M;
}

struct RansEnc {
    uint32_t x = 1u << 23;
    uint8_t buf[4096];
    uint8_t* ptr = buf + sizeof(buf);
    void put(uint32_t cum, uint32_t freq, uint32_t scaleBits, uint32_t rcp) {
        const uint32_t xMax = (((1u << 23) >> scaleBits) << 8) * freq;
        while (x >= xMax) {
            *--ptr = (uint8_t)(x & 0xFF);
            x >>= 8;
        }
        uint32_t q, r;
        if (freq == 1) { q = x; r = 0; }
        else {
            q = (uint32_t)(((uint64_t)x * rcp) >> 32);
            r = x - q * freq;
            if (r >= freq) { ++q; r -= freq; }
        }
        x = (q << scaleBits) + r + cum;
    }
    void finish(std::vector<uint8_t>& out) {
        ptr -= 4;
        ptr[0] = (uint8_t)(x & 0xFF);
        ptr[1] = (uint8_t)((x >> 8) & 0xFF);
        ptr[2] = (uint8_t)((x >> 16) & 0xFF);
        ptr[3] = (uint8_t)((x >> 24) & 0xFF);
        out.assign(ptr, buf + sizeof(buf));
    }
};

struct RansDec {
    uint32_t x = 0;
    const uint8_t* p = nullptr;
    const uint8_t* end = nullptr;
    bool init(const uint8_t* b, const uint8_t* e) {
        if (e - b < 4) return false;
        x = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
        p = b + 4;
        end = e;
        return x >= (1u << 23) && x < (1u << 31);
    }
    bool get(uint32_t scaleBits, uint32_t M, const uint8_t* lut,
            const uint16_t* freq, const uint16_t* cum, uint32_t& sym) {
        const uint32_t slot = x & (M - 1);
        const uint32_t s = lut[slot];
        sym = s;
        x = (uint32_t)freq[s] * (x >> scaleBits) + slot - (uint32_t)cum[s];
        while (x < (1u << 23)) {
            if (p >= end) return false;
            x = (x << 8) | *p++;
        }
        return true;
    }
};

int main() {
    std::mt19937 rng(12345);
    for (int trial = 0; trial < 20000; ++trial) {
        uint32_t K = 1 + rng() % 20;
        uint32_t m = 1 + rng() % 127;
        std::vector<uint32_t> syms(m), counts(K, 0);
        // ensure all K symbols appear
        if (m < K) { K = m; }
        counts.assign(K, 0);
        for (uint32_t i = 0; i < m; ++i) {
            syms[i] = i < K ? i : rng() % K;
            counts[syms[i]]++;
        }
        std::vector<uint8_t> cnt(K);
        for (uint32_t s = 0; s < K; ++s) cnt[s] = (uint8_t)counts[s];
        uint32_t scaleBits = K <= 16 ? 6 : (K <= 64 ? 7 : 8);
        uint32_t M = 1u << scaleBits;
        uint16_t freq[128], cum[128];
        if (!buildFreqs(cnt.data(), K, m, scaleBits, freq, cum)) { std::printf("buildFreqs fail\n"); return 1; }
        std::vector<uint32_t> rcp(K);
        for (uint32_t s = 0; s < K; ++s) rcp[s] = freq[s] == 1 ? 0 : (uint32_t)(0x100000000ull / freq[s]);
        RansEnc enc;
        for (int i = (int)m - 1; i >= 0; --i) enc.put(cum[syms[i]], freq[syms[i]], scaleBits, rcp[syms[i]]);
        std::vector<uint8_t> stream;
        enc.finish(stream);
        uint8_t lut[256];
        for (uint32_t s = 0; s < K; ++s)
            for (uint32_t j = 0; j < freq[s]; ++j) lut[cum[s] + j] = (uint8_t)s;
        RansDec dec;
        if (!dec.init(stream.data(), stream.data() + stream.size())) { std::printf("init fail t=%d K=%u m=%u sz=%zu st=%08X\n", trial, K, m, stream.size(), enc.x); return 1; }
        for (uint32_t i = 0; i < m; ++i) {
            uint32_t s = 0;
            if (!dec.get(scaleBits, M, lut, freq, cum, s) || s != syms[i]) {
                std::printf("decode fail t=%d i=%u K=%u m=%u got=%u want=%u\n", trial, i, K, m, s, syms[i]);
                return 1;
            }
        }
        if (dec.x != (1u << 23)) { std::printf("final state fail t=%d st=%08X\n", trial, dec.x); return 1; }
    }
    std::printf("RANS_PROTO_OK\n");
    return 0;
}
