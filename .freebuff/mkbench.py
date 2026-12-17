import tempfile, shutil, pathlib, subprocess, os
root = pathlib.Path('.').resolve()
tmp = pathlib.Path(tempfile.gettempdir()) / 'fvcbench2'
(tmp / 'fvc6').mkdir(parents=True, exist_ok=True)
h = (root / 'src/underlying/data/chart/fvc6/fvc6.h').read_text(encoding='utf-8')
a = h.index('static inline std::vector<ShardSpan> planShards(const Note* notes, size_t n) {')
b = h.index('// ============================================================\n// Whole-file encode:', a)
# forced planner reads env FVC_FORCE_D
new = r'''static inline std::vector<ShardSpan> planShards(const Note* notes, size_t n) {
	const char* env = std::getenv("FVC_FORCE_D");
	double D = env ? std::atof(env) : 1.0;
	if (D < 0.125) D = 0.125;
	if (D > 4.0) D = 4.0;
	const double unit = kShardUnitSeconds;
	const uint8_t units = (uint8_t)std::max(1, std::min(32, (int)std::llround(D / unit)));
	std::vector<ShardSpan> spans;
	size_t i = 0;
	while (i < n) {
		const double base = std::floor(notes[i].pos / unit) * unit;
		const double end = base + (double)units * unit;
		size_t endIdx = lowerBoundPos(notes, n, i, end);
		if (endIdx <= i) endIdx = i + 1;
		spans.push_back(ShardSpan{ i, endIdx - i, base, units });
		i = endIdx;
	}
	return spans;
}

'''
h = h[:a] + new + h[b:]
if '#include <cstdlib>' not in h:
    h = '#include <cstdlib>\n' + h
(tmp / 'fvc6' / 'fvc6.h').write_text(h, encoding='utf-8')
shutil.copy('/tmp/fvcbench/bench.cpp' if os.path.exists('/tmp/fvcbench/bench.cpp') else str(pathlib.Path(tempfile.gettempdir()) / 'fvcbench' / 'bench.cpp'), tmp / 'bench.cpp')
# bench.cpp references g_forcedShardSeconds? current copy didn't; check
src = (tmp / 'bench.cpp').read_text(encoding='utf-8')
src = src.replace('g_forcedShardSeconds=D;', '')
(tmp / 'bench.cpp').write_text(src, encoding='utf-8')
bat = tmp / 'build.bat'
bat.write_text('@echo off\r\nsetlocal\r\ncall "C:\\Program Files\\Microsoft Visual Studio\\2022\\Community\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul\r\ncd /d "' + str(tmp) + '"\r\ncl /nologo /std:c++17 /O2 /EHsc /D_CRT_SECURE_NO_WARNINGS /I"' + str(tmp) + '" bench.cpp /Fe:bench.exe\r\nif errorlevel 1 exit /b 1\r\n', encoding='mbcs')
print(tmp)
