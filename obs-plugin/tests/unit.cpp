// Tests for the edit list and the audio history. No OBS needed.
#include "edl.hpp"
#include "pcm-ring.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace tl;
static int failures = 0;
#define CHECK(x) \
	do { \
		if (!(x)) { \
			printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); \
			failures++; \
		} \
	} while (0)

static Cut hard(int track) { return {track, "", 0}; }
static Cut fade(int track, int64_t d) { return {track, "fade_transition", d}; }

static void untouchedTimeIsDefault()
{
	Edl e;
	e.reset(2);
	CHECK(e.at(5 * SEC).to == 2);
	CHECK(e.blocks(0, 10 * SEC).size() == 1);
}

static void hardCutIsExact()
{
	Edl e;
	e.reset(0);
	CHECK(e.addCut(10 * SEC, hard(1), 0));
	CHECK(e.at(10 * SEC - 1).to == 0);
	CHECK(e.at(10 * SEC).to == 1);
	CHECK(e.at(10 * SEC).mix == 1.0);
}

static void fadeIsCentredOnTheCut()
{
	Edl e;
	e.reset(0);
	CHECK(e.addCut(10 * SEC, fade(1, SEC), 0));
	CHECK(e.at(9 * SEC).to == 0);
	const Mix mid = e.at(10 * SEC);
	CHECK(mid.from == 0 && mid.to == 1 && std::fabs(mid.mix - 0.5) < 1e-9);
	CHECK(e.at(9600 * MS).mix < 0.11);
	CHECK(e.at(11 * SEC).mix == 1.0);
}

static void fadesNeverOverlap()
{
	Edl e;
	e.reset(0);
	e.addCut(10 * SEC, fade(1, 4 * SEC), 0);
	e.addCut(11 * SEC, fade(2, 4 * SEC), 0);
	CHECK(e.at(10 * SEC).duration == SEC);
	CHECK(e.at(11 * SEC).duration == SEC);
	double last = -1;
	for (int64_t t = 9500 * MS; t < 10500 * MS; t += 10 * MS) {
		CHECK(e.at(t).to == 1 && e.at(t).mix >= last);
		last = e.at(t).mix;
	}
	CHECK(e.at(10500 * MS).to == 2);
}

static void lockedTimeCannotChange()
{
	Edl e;
	e.reset(0);
	CHECK(!e.addCut(5 * SEC, hard(1), 5 * SEC));
	CHECK(!e.addCut(5400 * MS, fade(1, SEC), 5 * SEC)); // its fade starts too early
	CHECK(e.addCut(8 * SEC, fade(1, 2 * SEC), 5 * SEC));
	CHECK(!e.moveCut(8 * SEC, 9 * SEC, 7500 * MS));
	CHECK(!e.removeCut(8 * SEC, 7500 * MS));
	CHECK(!e.addCut(9 * SEC, hard(2), 7500 * MS)); // would shorten the running fade
	CHECK(e.addCut(10 * SEC, hard(2), 7500 * MS));
}

static void movingStaysBetweenNeighbours()
{
	Edl e;
	e.reset(0);
	e.addCut(10 * SEC, hard(1), 0);
	e.addCut(20 * SEC, hard(2), 0);
	CHECK(e.moveCut(10 * SEC, 15 * SEC, 0));
	CHECK(e.at(12 * SEC).to == 0 && e.at(15 * SEC).to == 1);
	CHECK(!e.moveCut(15 * SEC, 20 * SEC, 0));
	CHECK(!e.moveCut(20 * SEC, 15 * SEC, 0));
	CHECK(!e.moveCut(11 * SEC, 12 * SEC, 0));
}

static void rangeRestoresWhatFollowed()
{
	Edl e;
	e.reset(0);
	e.addCut(10 * SEC, hard(1), 0);
	e.addCut(14 * SEC, hard(2), 0);
	CHECK(e.setRange(12 * SEC, 16 * SEC, hard(0), 0));
	CHECK(e.at(11 * SEC).to == 1);
	CHECK(e.at(15 * SEC).to == 0);
	CHECK(e.at(16 * SEC).to == 2);
	const auto b = e.blocks(9 * SEC, 20 * SEC);
	CHECK(b.size() == 4 && b[2].track == 0 && b[2].start == 12 * SEC && b[2].end == 16 * SEC);
}

static void pruneChangesNothingAhead()
{
	Edl e;
	e.reset(0);
	for (int i = 1; i <= 50; i++)
		e.addCut(i * SEC, hard(i % 3), 0);
	const Mix before = e.at(45 * SEC);
	e.prune(45 * SEC);
	CHECK(e.size() < 50);
	CHECK(e.at(45 * SEC).to == before.to && e.at(45 * SEC).from == before.from);
	CHECK(e.at(49 * SEC).to == 49 % 3);
}

static void audioComesBackSampleForSample()
{
	PcmRing r(48000, 2);
	const int64_t base = 1234567890123456789;
	std::vector<float> l(1024), rr(1024);
	const float *in[2] = {l.data(), rr.data()};
	for (int k = 0; k < 100; k++) {
		for (int i = 0; i < 1024; i++)
			l[i] = rr[i] = float(k * 1024 + i);
		r.push(base + int64_t(k) * 1024 * SEC / 48000, in, 1024);
	}
	std::vector<float> a(5000, 0.f), b(5000, 0.f);
	float *out[2] = {a.data(), b.data()};
	r.mixInto(base + SEC / 2, out, 5000, [](size_t) { return 1.0f; });
	for (int i = 0; i < 5000; i++)
		CHECK(a[i] == float(24000 + i) && b[i] == a[i]);
	r.dropBefore(base + SEC);
	std::fill(a.begin(), a.end(), 0.f);
	r.mixInto(base, out, 1000, [](size_t) { return 1.0f; });
	CHECK(a[0] == 0.f && a[999] == 0.f); // dropped audio reads as silence
}

// A push that runs over into the next one (its source began part way in).
static void overlapKeepsBothPushes()
{
	PcmRing r(48000, 2);
	std::vector<float> l(1024), rr(1024);
	const float *in[2] = {l.data(), rr.data()};
	for (int at : {0, 1024, 2300, 3072}) { // the third should start at 2048
		for (int i = 0; i < 1024; i++)
			l[i] = float(at + i), rr[i] = -l[i];
		r.push(int64_t(at) * SEC / 48000, in, 1024);
	}
	std::vector<float> a(4096, 0.f), b(4096, 0.f);
	float *out[2] = {a.data(), b.data()};
	r.mixInto(0, out, 4096, [](size_t) { return 1.0f; });
	for (int i = 0; i < 4096; i++) {
		const float want = i >= 2048 && i < 2300 ? 0.f : float(i);
		CHECK(a[i] == want && b[i] == -want);
	}
	CHECK(r.seams().size() == 2);
}

int main()
{
	untouchedTimeIsDefault();
	hardCutIsExact();
	fadeIsCentredOnTheCut();
	fadesNeverOverlap();
	lockedTimeCannotChange();
	movingStaysBetweenNeighbours();
	rangeRestoresWhatFollowed();
	pruneChangesNothingAhead();
	audioComesBackSampleForSample();
	overlapKeepsBothPushes();
	printf(failures ? "%d checks failed\n" : "all unit tests passed\n", failures);
	return failures != 0;
}
