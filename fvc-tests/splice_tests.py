import io

path = 'src/underlying/data/chart/all_tests_sendoff/test_chart_format.cpp'
with io.open(path, 'r', encoding='utf-8', newline='') as f:
    src = f.read()

with io.open('fvc-tests/new_spam_block.txt', 'r', encoding='utf-8', newline='') as f:
    block = f.read()

start = src.index('static void testSpamJackConstants() {')
end = src.index('int main() {')
src = src[:start] + block + src[end:]

src = src.replace('CHECK(fvc8::kVersion == 10);', 'CHECK(fvc8::kVersion == 11);')
src = src.replace('(uint16_t)7, (uint16_t)9 }', '(uint16_t)7, (uint16_t)9, (uint16_t)10 }')
src = src.replace('''\ttestSpamJackConstants();
\ttestSpamJackRoundTrip();
\ttestSpamJackExactnessFallback();
\ttestSpamJackShardSplitting();
\ttestSpamJackMixedStreamDecode();
\ttestSpamJackCorruption();''', '''\ttestSpamTrackConstants();
\ttestSpamTrackLayout();
\ttestSpamTrackTenMillionMarker();
\ttestSpamTrackExactnessFallback();
\ttestSpamTrackMixedAndChunking();
\ttestSpamTrackCorruption();''')

with io.open(path, 'w', encoding='utf-8', newline='') as f:
    f.write(src)
print('spliced')
