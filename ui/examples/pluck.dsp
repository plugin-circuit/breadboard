import("stdfaust.lib");
declare name "Pluck";
declare options "[nvoices:8]";

freq = hslider("freq", 220, 20, 8000, 0.01);
gain = hslider("gain", 0.5, 0, 1, 0.01);
gate = button("gate");

ring   = hslider("Ring", 0.99, 0.9, 0.999, 0.001);
bright = hslider("Brightness", 0.6, 0, 1, 0.01);

period = ma.SR / freq;
pick   = gate > gate';
burst  = no.noise * (ba.countup(period, pick) < period);
damp(x) = x * (0.5 + bright / 2) + x' * (0.5 - bright / 2);
string = + ~ (de.fdelay(4096, period - 1.5) : damp : *(ring));

process = burst * 0.15 : string : *(gain) : fi.dcblocker <: _, _;
