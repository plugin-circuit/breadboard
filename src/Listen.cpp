#include "Listen.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace breadboard {

namespace {

void fft(std::vector<std::complex<double>> &x) {
	const size_t n = x.size();
	for (size_t i = 1, j = 0; i < n; ++i) {
		size_t bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) std::swap(x[i], x[j]);
	}
	for (size_t size = 2; size <= n; size *= 2) {
		const auto step = std::polar(1.0, -2 * std::numbers::pi / double(size));
		for (size_t start = 0; start < n; start += size) {
			std::complex<double> w = 1;
			for (size_t k = 0; k < size / 2; ++k, w *= step) {
				const auto a = x[start + k], b = x[start + k + size / 2] * w;
				x[start + k] = a + b;
				x[start + k + size / 2] = a - b;
			}
		}
	}
}

double round1(double v) { return std::round(v * 10) / 10; }
double decibels(double v) { return round1(20 * std::log10(std::max(v, 1e-6))); }

} // namespace

choc::value::Value analyse(const Recording &r, double sampleRate) {
	const auto n = r.used;
	double peak = 0, energy = 0, sum = 0;
	size_t loudest = 0;
	for (size_t i = 0; i < n; ++i) {
		const double v = r.samples[i];
		if (std::abs(v) > peak) peak = std::abs(v), loudest = i;
		energy += v * v;
		sum += v;
	}
	auto out = choc::value::createObject({});
	out.addMember("seconds", round1(double(n) / sampleRate));
	if (r.noteCount || !r.audio)
		out.addMember("notesSent", choc::value::createArray(uint32_t(r.noteCount), [&](uint32_t i) {
			              const auto &note = r.notes[i];
			              return choc::value::createObject({}, "seconds", std::round(double(note.at) / sampleRate * 1000) / 1000, "key", int32_t(note.key),
			                                               "velocity", std::round(note.velocity * 100) / 100.0);
		              }));
	if (!r.audio) return out;
	out.addMember("silent", peak < 1e-4);
	out.addMember("clips", peak >= 1.0);
	out.addMember("peakDb", decibels(peak));
	out.addMember("rmsDb", decibels(std::sqrt(energy / double(std::max<size_t>(n, 1)))));
	out.addMember("dcOffset", std::round(sum / double(std::max<size_t>(n, 1)) * 1000) / 1000);
	if (peak < 1e-4) return out;

	// the spectrum from the loudest moment on
	const size_t size = 16384;
	const size_t from = n > size ? std::min(loudest, n - size) : 0;
	std::vector<std::complex<double>> x(size);
	for (size_t i = 0; i < size && from + i < n; ++i)
		x[i] = double(r.samples[from + i]) * (0.5 - 0.5 * std::cos(2 * std::numbers::pi * double(i) / double(size)));
	fft(x);
	std::vector<double> level(size / 2);
	double weighted = 0, total = 0;
	for (size_t k = 1; k < size / 2; ++k) {
		level[k] = std::abs(x[k]) * 4 / double(size); // Hann: a sine reads as its amplitude
		weighted += level[k] * level[k] * double(k);
		total += level[k] * level[k];
	}
	std::vector<size_t> peaks;
	for (size_t k = 2; k + 1 < size / 2; ++k)
		if (level[k] > level[k - 1] && level[k] >= level[k + 1] && level[k] > 1e-4) peaks.push_back(k);
	std::sort(peaks.begin(), peaks.end(), [&](size_t a, size_t b) { return level[a] > level[b]; });
	peaks.resize(std::min<size_t>(peaks.size(), 6));
	const double bin = sampleRate / double(size);
	out.addMember("centroidHz", round1(total > 0 ? weighted / total * bin : 0));
	out.addMember("strongest", choc::value::createArray(uint32_t(peaks.size()), [&](uint32_t i) {
		              return choc::value::createObject({}, "hz", round1(double(peaks[i]) * bin), "db", decibels(level[peaks[i]]));
	              }));
	return out;
}

} // namespace breadboard
