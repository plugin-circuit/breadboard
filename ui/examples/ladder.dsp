import("stdfaust.lib");
declare name "Ladder Synth";
declare options "[nvoices:8]";

freq = hslider("freq", 220, 20, 8000, 0.01);
gain = hslider("gain", 0.5, 0, 1, 0.01);
gate = button("gate");

detune = hslider("Detune[unit:ct]", 9, 0, 50, 0.1) : si.smoo;
cutoff = hslider("Cutoff[unit:Hz][scale:log]", 1200, 60, 12000, 1) : si.smoo;
reso   = hslider("Resonance", 0.35, 0, 0.95, 0.01) : si.smoo;
attack = hslider("Attack[unit:s]", 0.005, 0.001, 2, 0.001);
decay  = hslider("Decay[unit:s]", 0.3, 0.01, 3, 0.01);

cents(c) = 2 ^ (c / 1200);
osc = (os.sawtooth(freq) + os.sawtooth(freq * cents(detune))) / 2;
env = en.adsr(attack, decay, 0.5, 0.25, gate);
sweep = min(ma.SR * 0.45, cutoff * (0.4 + env));

process = osc : ve.moog_vcf_2bn(reso, sweep) : *(env * gain * 0.6) <: _, _;
