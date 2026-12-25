import("stdfaust.lib");
declare name "Chord";
declare options "[midi:on]";
// Each key plays a chord.
// A MIDI effect makes no sound itself. It reads keys from [midi:key N] and plays notes with [midi:keyon N].

minor = checkbox("Minor");
ninth = checkbox("Ninth");
level = hslider("Velocity", 0.7, 0.01, 1, 0.01);

KEYS = 128;
key(k) = checkbox("v:keys/key %k[midi:key %k][hidden:1]") > 0;
held(k) = ba.if(k < 0, 0, key(max(0, k)));

sounds(k) = (held(k) + held(k - 3) * minor + held(k - 4) * (1 - minor) + held(k - 7) + held(k - 14) * ninth) > 0;
note(k) = sounds(k) <: _, (level : ba.sAndH(sounds(k) > sounds(k)')) : * : hbargraph("v:notes/note %k[midi:keyon %k][hidden:1]", 0, 1);
process = attach(0, par(k, KEYS, note(k)) :> _);
