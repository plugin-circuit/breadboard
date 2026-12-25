import("stdfaust.lib");
declare name "Tone B";
declare options "[nvoices:4]";
freq = nentry("freq", 440, 20, 20000, 0.01);
gain = nentry("gain", 0.5, 0, 1, 0.01);
gate = button("gate");
bright = hslider("Bright", 0.3, 0, 1, 0.01);
level = hslider("Level", 0.9, 0, 1, 0.01);
process = os.osc(freq * 2) * gain * en.asr(0.005, 1, 0.02, gate) * level * (1 + bright * 1e-6) <: _, _;
