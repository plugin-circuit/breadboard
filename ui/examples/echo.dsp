import("stdfaust.lib");
declare name "Dub Echo";

time     = hslider("Time[unit:ms]", 320, 20, 1000, 1) : si.smoo;
feedback = hslider("Feedback", 0.5, 0, 0.95, 0.01) : si.smoo;
tone     = hslider("Tone[unit:Hz][scale:log]", 2500, 200, 12000, 1) : si.smoo;
mix      = hslider("Mix", 0.35, 0, 1, 0.01) : si.smoo;

echo = + ~ (de.fdelay(1 << 18, time * ma.SR / 1000) : fi.lowpass(1, tone) : *(feedback));
channel(x) = x * (1 - mix) + (x : echo) * mix;

process = channel, channel;
