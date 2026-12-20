#include "fvc6/fvc6.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>

static double nowSec() {
	using clock = std::chrono::steady_clock;
	static const clock::time_point start = clock::now();
	return std::chrono::duration<double>(clock::now() - start).count();
}

using fvc6::Note;

int main() {
	const size_t n = 16756847;
	const int64_t first = 45LL * 10000000000000LL + 232368;
	const int64_t gap = 596771;
	std::vector<Note> dst(n);
	auto run = [&](const char* name, const std::function<void()>& fn) {
		fn();
		double best = 1e9;
		for (int r = 0; r < 3; ++r) {
			double t0 = nowSec();
			fn();
			double dt = nowSec() - t0;
			if (dt < best) best = dt;
		}
		std::printf("%-28s %.4f s  %.2f ns/note\n", name, best, best * 1e9 / (double)n);
	};
	run("posOfTick pos only", [&]() {
		int64_t tick = first;
		for (size_t i = 0; i < n; ++i) { dst[i].pos = fvc6::posOfTick(tick); tick += gap; }
	});
	run("simple add pos only", [&]() {
		const double base = 45.0;
		for (size_t i = 0; i < n; ++i) dst[i].pos = base + (double)i;
	});
	run("multiply approx pos", [&]() {
		const double inv = 1e-13;
		int64_t tick = first;
		for (size_t i = 0; i < n; ++i) { dst[i].pos = (double)tick * inv; tick += gap; }
	});
	run("incremental add pos", [&]() {
		const double base = fvc6::posOfTick(first);
		const double step = 596771.0 / 1e10 / 1000.0;
		double p = base;
		for (size_t i = 0; i < n; ++i) { dst[i].pos = p; p += step; }
	});
	run("sse2 divpd pos pairs", [&]() {
		const __m128d c1 = _mm_set1_pd(1e10);
		const __m128d c2 = _mm_set1_pd(1000.0);
		int64_t tick = first;
		for (size_t i = 0; i + 1 < n; i += 2) {
			__m128d x = _mm_set_pd((double)(tick + gap), (double)tick);
			__m128d y = _mm_div_pd(x, c1);
			__m128d z = _mm_div_pd(y, c2);
			double out[2];
			_mm_storeu_pd(out, z);
			dst[i].pos = out[0];
			dst[i + 1].pos = out[1];
			tick += gap * 2;
		}
	});
	run("posOfTick full fused regular", [&]() {
		int64_t tick = first;
		for (size_t i = 0; i < n; ++i) {
			Note& q = dst[i];
			q.pos = fvc6::posOfTick(tick);
			q.dur = 0.0;
			q.idx = (uint32_t)i & 3;
			q.kindLo = (uint32_t)i & 1;
			tick += gap;
		}
	});
	run("posOfTick full fused stream", [&]() {
		int64_t tick = first;
		for (size_t i = 0; i < n; ++i) {
			Note& q = dst[i];
			const double p = fvc6::posOfTick(tick);
			_mm_stream_si64((long long*)&q.pos, (long long)fvc6::bitsOf(p));
			_mm_stream_si64((long long*)&q.dur, (long long)fvc6::bitsOf(0.0));
			_mm_stream_si64((long long*)&q.idx, (long long)((uint64_t)((uint32_t)i & 3) | ((uint64_t)((uint32_t)i & 1) << 32)));
			tick += gap;
		}
		_mm_sfence();
	});
	run("approx pos full fused stream", [&]() {
		const double inv = 1e-13;
		int64_t tick = first;
		for (size_t i = 0; i < n; ++i) {
			Note& q = dst[i];
			const double p = (double)tick * inv;
			_mm_stream_si64((long long*)&q.pos, (long long)fvc6::bitsOf(p));
			_mm_stream_si64((long long*)&q.dur, (long long)fvc6::bitsOf(0.0));
			_mm_stream_si64((long long*)&q.idx, (long long)((uint64_t)((uint32_t)i & 3) | ((uint64_t)((uint32_t)i & 1) << 32)));
			tick += gap;
		}
		_mm_sfence();
	});
	return 0;
}
