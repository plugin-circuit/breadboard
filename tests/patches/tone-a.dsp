import("stdfaust.lib");
declare name "Tone A";
declare options "[nvoices:4]";
freq = nentry("freq", 440, 20, 20000, 0.01);
gain = nentry("gain", 0.5, 0, 1, 0.01);
gate = button("gate");
level = hslider("Level", 0.5, 0, 1, 0.01);
extra = hslider("Extra", 0.25, 0, 1, 0.01);
process = os.osc(freq) * gain * en.asr(0.005, 1, 0.02, gate) * level * (1 + extra * 1e-6) <: _, _;
