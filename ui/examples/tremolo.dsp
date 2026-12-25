import("stdfaust.lib");
declare name "Tremolo";

rate   = hslider("Rate[unit:Hz]", 4, 0.1, 20, 0.1);
depth  = hslider("Depth", 0.7, 0, 1, 0.01) : si.smoo;
spread = checkbox("Stereo");

lfo(phase) = 1 - depth * (0.5 + 0.5 * sin(2 * ma.PI * (os.phasor(1, rate) + phase)));

process = *(lfo(0)), *(lfo(spread * 0.5));
